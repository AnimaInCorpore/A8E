/********************************************************************
*
*
*
* Atari I/O
*
* (c) 2004 Sascha Springer
*
* NTSC: 1.789773 MHz, 262 lines, 59.92 Hz
* PAL: 1.773447 MHz, 312 lines, 49.86 Hz
* 114 clocks per line
*
*
*
********************************************************************/

#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "6502.h"
#include "AtariIo.h"
#include "Gtia.h"
#include "Antic.h"
#include "Pia.h"
#include "Pokey.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

#define CLIP(a) MAX(0, MIN(255, a))
#define DLI_HORIZONTAL_OFFSET 7u

typedef struct
{
	u8 cEnabled;
	u8 cDelayOneCycle;
} NmiSourceTiming_t;

static void AtariIoResetNmiEnableTiming(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cNmien = SRAM[IO_NMIEN] & (NMI_DLI | NMI_VBI | NMI_RESET);

	pIoData->cNmienEnabledByCycle7 = cNmien;
	pIoData->cNmienEnabledByCycle8 = cNmien;
	pIoData->cNmienEnabledOnCycle7Mask = 0;
}

static NmiSourceTiming_t AtariIoCurrentLineNmiSourceState(const IoData_t *pIoData, u8 cSourceMask)
{
	NmiSourceTiming_t tState = {0, 0};

	if((pIoData->cNmienEnabledByCycle8 & cSourceMask) == 0)
	{
		return tState;
	}

	if(pIoData->cNmienEnabledOnCycle7Mask & cSourceMask)
	{
		tState.cEnabled = 1;
		tState.cDelayOneCycle = 1;
		return tState;
	}

	if(pIoData->cNmienEnabledByCycle7 & cSourceMask)
	{
		tState.cEnabled = 1;
	}

	return tState;
}

/* Called after each drawn scanline: advance the 4-bit mode-line row counter
 * and decide whether the next scanline fetches a new display list command
 * (AHRM 4.7).  Exit lines use the VSCROL comparison latched at cycle 108.
 */
static void AtariIoEvaluateModeLineEnd(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u32 lCurrentDisplayLine = pIoData->tVideoData.lCurrentDisplayLine;
	u8 bEnded;

	if(!(SRAM[IO_DMACTL] & 0x20))
	{
		return;
	}

	if(lCurrentDisplayLine < 8 || lCurrentDisplayLine > 247)
	{
		return;
	}

	/* Only evaluate while a fetched mode line is in progress. */
	if(pIoData->lNextDisplayListLine <= lCurrentDisplayLine)
	{
		return;
	}

	/* JVB waits for vertical blank regardless of its height. */
	if((pIoData->cCurrentDisplayListCommand & 0x4f) == 0x41)
	{
		return;
	}

	if(pIoData->bModeLineScrollExit)
	{
		bEnded = pIoData->bModeLineEndsThisLine;
	}
	else
	{
		bEnded = (pIoData->cModeLineRowCounter == pIoData->cModeLineEndRow);
	}

	if(bEnded)
	{
		pIoData->lNextDisplayListLine = lCurrentDisplayLine + 1;
	}
	else
	{
		pIoData->cModeLineRowCounter = (pIoData->cModeLineRowCounter + 1) & 0x0f;
		if(pIoData->lNextDisplayListLine == lCurrentDisplayLine + 1)
		{
			pIoData->lNextDisplayListLine = lCurrentDisplayLine + 2;
		}
	}
}

static void AtariIoAdvanceScanline(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pIoData->tVideoData.lCurrentDisplayLine++;

	if(pIoData->tVideoData.lCurrentDisplayLine == 248)
	{
		pIoData->llDliCycle = CYCLE_NEVER;
		/* NMIST DLI is cleared at the start of VBL (line 248). */
		RAM[IO_NMIRES_NMIST] &= ~NMI_DLI;
	}

	if(pIoData->tVideoData.lCurrentDisplayLine >= pIoData->lLinesPerScreen)
	{
		pIoData->tVideoData.lCurrentDisplayLine = 0;
		pIoData->lNextDisplayListLine = 8;
		/* Only IR bit 6 is cleared across vertical blank (AHRM 4.6), so the
		 * VS bit of the last mode line still counts for region entry. */
		pIoData->cCurrentDisplayListCommand &= (u8)~0x40;
		pIoData->cModeLineRowCounter = 0;
		pIoData->cModeLineEndRow = 0;
		pIoData->bModeLineScrollExit = 0;
		pIoData->bModeLineExitDli = 0;
		pIoData->bModeLineEndsThisLine = 0;
		memset(pIoData->tVideoData.pPriorityData, 0, PIXELS_PER_LINE * LINES_PER_SCREEN_MAX);
	}

	RAM[IO_VCOUNT] = pIoData->tVideoData.lCurrentDisplayLine >> 1;

	/* Replayed JVB+DLI ($C1) issues one DLI per scanline until VBL. */
	if((pIoData->cCurrentDisplayListCommand & 0xcf) == 0xc1 &&
	   pIoData->tVideoData.lCurrentDisplayLine >= 8 &&
	   pIoData->tVideoData.lCurrentDisplayLine <= 247)
	{
		pIoData->llDliCycle = pIoData->llDisplayListFetchCycle + DLI_HORIZONTAL_OFFSET;
	}

	if(pIoData->tVideoData.lCurrentDisplayLine == 248)
	{
		/* VBI NMIST latches at cycle 7 of scan line 248; the NMI itself
		 * fires at cycle 8, gated by the same NMIEN deadlines as the DLI
		 * (AHRM 4.8). llDisplayListFetchCycle already points at line 248.
		 */
		pIoData->llVbiCycle =
			pIoData->llDisplayListFetchCycle + DLI_HORIZONTAL_OFFSET;
	}
}

/********************************************************************
*
* XEX boot loader - 6502 code loaded into $0700 by Atari OS boot.
*
* Reads XEX data from sequential sectors (starting at sector 4)
* via SIO SIOV ($E459), parses segment headers ($FF $FF start end),
* copies data to target addresses, calls INITAD ($02E2) after each
* segment if set, and jumps through RUNAD ($02E0) when the stream ends.
*
* Zero page: $43/$44=dest ptr, $45/$46=end addr, $47=buf index,
*            $48=bytes left, $49/$4A=sector number.
* Sector buffer address is patched during XEX->ATR conversion so it
* does not overlap any segment payload.
*
********************************************************************/

static const u8 aXexBootLoader[] =
	{
		/* $0700: Boot header (6 bytes consumed by Atari OS) */
		0x00, /* flags */
		0x03, /* 3 boot sectors */
		0x00,
		0x07, /* load address $0700 */
		0x07,
		0x07, /* init address $0707 */
		0x60, /* $0706: RTS (safety) */

		/* $0707: Entry - clear RUNAD/INITAD and init state */
		0xA9,
		0x00, /* LDA #$00 */
		0x8D,
		0xE0,
		0x02, /* STA $02E0 ; clear RUNAD */
		0x8D,
		0xE1,
		0x02, /* STA $02E1 */
		0x8D,
		0xE2,
		0x02, /* STA $02E2 ; clear INITAD */
		0x8D,
		0xE3,
		0x02, /* STA $02E3 */
		0x85,
		0x48, /* STA $48   ; bytes_left = 0 */
		0xA9,
		0x04, /* LDA #$04 */
		0x85,
		0x49, /* STA $49   ; sector = 4 */
		0xA9,
		0x00, /* LDA #$00 */
		0x85,
		0x4A, /* STA $4A */

		/* $071F: parse_header */
		0x20,
		0x84,
		0x07, /* JSR get_byte ($0784) */
		0xC9,
		0xFF, /* CMP #$FF */
		0xD0,
		0x52, /* BNE run_addr ($0778) */
		0x20,
		0x84,
		0x07, /* JSR get_byte */
		0xC9,
		0xFF, /* CMP #$FF */
		0xD0,
		0x4B, /* BNE run_addr ($0778) */
		0x20,
		0x84,
		0x07, /* JSR get_byte ; start_lo */
		0x85,
		0x43, /* STA $43 */
		0x20,
		0x84,
		0x07, /* JSR get_byte ; start_hi */
		0x85,
		0x44, /* STA $44 */
		0x20,
		0x84,
		0x07, /* JSR get_byte ; end_lo */
		0x85,
		0x45, /* STA $45 */
		0x20,
		0x84,
		0x07, /* JSR get_byte ; end_hi */
		0x85,
		0x46, /* STA $46 */

		/* $0741: copy_loop */
		0x20,
		0x84,
		0x07, /* JSR get_byte ($0784) */
		0xA0,
		0x00, /* LDY #$00 */
		0x91,
		0x43, /* STA ($43),Y */
		0xE6,
		0x43, /* INC $43 */
		0xD0,
		0x02, /* BNE +2 */
		0xE6,
		0x44, /* INC $44 */

		/* $074E: check_end (dest > end means segment done; end is inclusive) */
		0xA5,
		0x44, /* LDA $44 */
		0xC5,
		0x46, /* CMP $46 */
		0x90,
		0xED, /* BCC copy_loop ($0741) */
		0xD0,
		0x06, /* BNE check_init ($075C) */
		0xA5,
		0x45, /* LDA $45 */
		0xC5,
		0x43, /* CMP $43 */
		0xB0,
		0xE5, /* BCS copy_loop ($0741) */
		/* fall through: dest_lo > end_lo -> segment done */

		/* $075C: check_init - call INITAD if set, then parse next segment */
		0xAD,
		0xE2,
		0x02, /* LDA $02E2 ; INITAD lo */
		0x0D,
		0xE3,
		0x02, /* ORA $02E3 ; INITAD hi (zero-page INIT routines are valid) */
		0xF0,
		0xBB, /* BEQ parse_header ($071F) ; no init */
		/* "JSR ($02E2)" via push return addr and JMP indirect */
		0xA9,
		0x07, /* LDA #$07  ; hi byte of ($076D-1) */
		0x48, /* PHA */
		0xA9,
		0x6C, /* LDA #$6C  ; lo byte of ($076D-1) */
		0x48, /* PHA */
		0x6C,
		0xE2,
		0x02, /* JMP ($02E2) ; INIT routine RTSs to $076D */
		/* $076D: return from INIT */
		0xA9,
		0x00, /* LDA #$00 */
		0x8D,
		0xE2,
		0x02, /* STA $02E2 ; clear INITAD */
		0x8D,
		0xE3,
		0x02, /* STA $02E3 */
		0x4C,
		0x1F,
		0x07, /* JMP parse_header ($071F) */

		/* $0778: run_addr */
		0xAD,
		0xE0,
		0x02, /* LDA $02E0 ; RUNAD lo */
		0x0D,
		0xE1,
		0x02, /* ORA $02E1 ; RUNAD hi (zero-page entry points are valid) */
		0xF0,
		0x03, /* BEQ done ($0783) */
		0x6C,
		0xE0,
		0x02, /* JMP ($02E0) */
		/* $0783: done */
		0x60, /* RTS */

		/* $0784: get_byte */
		0xA5,
		0x48, /* LDA $48 */
		0xD0,
		0x03, /* BNE have_byte ($078B) */
		0x20,
		0x95,
		0x07, /* JSR read_sector ($0795) */
		/* $078B: have_byte */
		0xA6,
		0x47, /* LDX $47 */
		0xBD,
		0x00,
		0x06, /* LDA $0600,X */
		0xE6,
		0x47, /* INC $47 */
		0xC6,
		0x48, /* DEC $48 */
		0x60, /* RTS */

		/* $0795: read_sector */
		0xA9,
		0x31, /* LDA #$31 */
		0x8D,
		0x00,
		0x03, /* STA $0300  ; DDEVIC */
		0xA9,
		0x01, /* LDA #$01 */
		0x8D,
		0x01,
		0x03, /* STA $0301  ; DUNIT */
		0xA9,
		0x52, /* LDA #$52 */
		0x8D,
		0x02,
		0x03, /* STA $0302  ; DCOMND */
		0xA9,
		0x40, /* LDA #$40 */
		0x8D,
		0x03,
		0x03, /* STA $0303  ; DSTATS */
		0xA9,
		0x00, /* LDA #$00 */
		0x8D,
		0x04,
		0x03, /* STA $0304  ; DBUFLO */
		0xA9,
		0x06, /* LDA #$06 */
		0x8D,
		0x05,
		0x03, /* STA $0305  ; DBUFHI */
		0xA9,
		0x07, /* LDA #$07 */
		0x8D,
		0x06,
		0x03, /* STA $0306  ; DTIMLO */
		0xA9,
		0x80, /* LDA #$80 */
		0x8D,
		0x08,
		0x03, /* STA $0308  ; DBYTLO */
		0xA9,
		0x00, /* LDA #$00 */
		0x8D,
		0x09,
		0x03, /* STA $0309  ; DBYTHI */
		0xA5,
		0x49, /* LDA $49 */
		0x8D,
		0x0A,
		0x03, /* STA $030A  ; DAUX1 */
		0xA5,
		0x4A, /* LDA $4A */
		0x8D,
		0x0B,
		0x03, /* STA $030B  ; DAUX2 */
		0x20,
		0x59,
		0xE4, /* JSR $E459  ; SIOV */
		0xE6,
		0x49, /* INC $49 */
		0xD0,
		0x02, /* BNE +2 */
		0xE6,
		0x4A, /* INC $4A */
		0xA9,
		0x00, /* LDA #$00 */
		0x85,
		0x47, /* STA $47    ; buf index = 0 */
		0xA9,
		0x80, /* LDA #$80 */
		0x85,
		0x48, /* STA $48    ; bytes_left = 128 */
		0x60, /* RTS */
};

#define XEX_BOOT_LOADER_BASE 0x0700u
#define XEX_BOOT_PATCH_GETBYTE_BUFLO_INDEX (0x078Eu - XEX_BOOT_LOADER_BASE)
#define XEX_BOOT_PATCH_GETBYTE_BUFHI_INDEX (0x078Fu - XEX_BOOT_LOADER_BASE)
#define XEX_BOOT_PATCH_DBUFLO_INDEX (0x07AAu - XEX_BOOT_LOADER_BASE)
#define XEX_BOOT_PATCH_DBUFHI_INDEX (0x07AFu - XEX_BOOT_LOADER_BASE)
#define XEX_BOOT_LOADER_RESERVED_START 0x0700u
#define XEX_BOOT_LOADER_RESERVED_END 0x087Fu

static int XexSegmentOverlapsRange(
	const u8 *pNormalizedData,
	u32 lNormalizedSize,
	u16 sRangeStart,
	u16 sRangeEnd)
{
	u32 lIndex = 0;

	while(lIndex + 5 < lNormalizedSize)
	{
		u16 sSegmentStart;
		u16 sSegmentEnd;
		u32 lSegmentSize;

		if(pNormalizedData[lIndex] != 0xFF || pNormalizedData[lIndex + 1] != 0xFF)
		{
			return 1;
		}

		sSegmentStart = (u16)(pNormalizedData[lIndex + 2] | (pNormalizedData[lIndex + 3] << 8));
		sSegmentEnd = (u16)(pNormalizedData[lIndex + 4] | (pNormalizedData[lIndex + 5] << 8));
		if(sSegmentEnd < sSegmentStart)
		{
			return 1;
		}
		lSegmentSize = (u32)(sSegmentEnd - sSegmentStart) + 1u;

		if(sSegmentEnd < sRangeStart || sSegmentStart > sRangeEnd)
		{
			/* no overlap */
		}
		else
		{
			return 1;
		}

		if(lIndex + 6u + lSegmentSize > lNormalizedSize)
		{
			return 1;
		}

		lIndex += 6u + lSegmentSize;
	}

	return 0;
}

static int XexChooseBootSectorBuffer(
	const u8 *pNormalizedData,
	u32 lNormalizedSize,
	u16 *pBufferAddress)
{
	u32 lCandidate;

	if(!XexSegmentOverlapsRange(pNormalizedData, lNormalizedSize, 0x0600, 0x067F))
	{
		*pBufferAddress = 0x0600;
		return 1;
	}

	for(lCandidate = 0x0880; lCandidate <= 0x4F80; lCandidate += 0x80)
	{
		u16 sCandidate = (u16)lCandidate;
		if(!XexSegmentOverlapsRange(pNormalizedData, lNormalizedSize, sCandidate, (u16)(sCandidate + 0x7F)))
		{
			*pBufferAddress = sCandidate;
			return 1;
		}
	}

	for(lCandidate = 0x5800; lCandidate <= 0x9F80; lCandidate += 0x80)
	{
		u16 sCandidate = (u16)lCandidate;
		if(!XexSegmentOverlapsRange(pNormalizedData, lNormalizedSize, sCandidate, (u16)(sCandidate + 0x7F)))
		{
			*pBufferAddress = sCandidate;
			return 1;
		}
	}

	return 0;
}

static int XexPatchBootLoaderBuffer(u8 *pLoader, u32 lLoaderSize, u16 sBufferAddress)
{
	if(!pLoader)
	{
		return 0;
	}

	if(lLoaderSize <= XEX_BOOT_PATCH_DBUFHI_INDEX)
	{
		return 0;
	}

	pLoader[XEX_BOOT_PATCH_GETBYTE_BUFLO_INDEX] = (u8)(sBufferAddress & 0xFF);
	pLoader[XEX_BOOT_PATCH_GETBYTE_BUFHI_INDEX] = (u8)(sBufferAddress >> 8);
	pLoader[XEX_BOOT_PATCH_DBUFLO_INDEX] = (u8)(sBufferAddress & 0xFF);
	pLoader[XEX_BOOT_PATCH_DBUFHI_INDEX] = (u8)(sBufferAddress >> 8);

	return 1;
}

static int IsXexFile(const char *pFileName)
{
	const char *pExt;

	if(!pFileName)
	{
		return 0;
	}

	pExt = strrchr(pFileName, '.');

	if(!pExt)
	{
		return 0;
	}

#ifdef _MSC_VER
	return (_stricmp(pExt, ".xex") == 0);
#else
	return (strcasecmp(pExt, ".xex") == 0);
#endif
}

typedef struct
{
	u16 sMagic;
	u16 sNumberOfParagraphs;
	u16 sSectorSize;
	u16 sNumberOfParagraphsHigh;
	u8 aUnused[8];
} XexAtrHeader_t;

#define MAX_DISK_SIZE (64 * 1024 * 256)

static int XexGetNormalizedSize(const u8 *pXexData, u32 lXexSize, u32 *pNormalizedSize)
{
	size_t lSize = 0;
	int lFoundSegment = 0;
	const u8 *pCurrent;
	const u8 *pEnd;

	if(pXexData == NULL || pNormalizedSize == NULL)
	{
		return 0;
	}
	if(lXexSize > MAX_DISK_SIZE)
	{
		return 0;
	}

	pCurrent = pXexData;
	pEnd = pXexData + lXexSize;

	while(pCurrent < pEnd)
	{
		while((size_t)(pEnd - pCurrent) >= 2u &&
			  pCurrent[0] == 0xFF &&
			  pCurrent[1] == 0xFF)
		{
			pCurrent += 2;
		}

		if(pCurrent >= pEnd)
		{
			break;
		}

		if((size_t)(pEnd - pCurrent) < 4u)
		{
			break;
		}

		{
			u16 sStart = (u16)(pCurrent[0] + (pCurrent[1] << 8));
			u16 sEnd = (u16)(pCurrent[2] + (pCurrent[3] << 8));
			size_t lSegmentSize;

			if(sEnd < sStart)
			{
				return 0;
			}

			lSegmentSize = (size_t)(sEnd - sStart) + 1u;
			pCurrent += 4;

			if(lSegmentSize > (size_t)(pEnd - pCurrent))
			{
				return 0;
			}

			if(lSize > (size_t)MAX_DISK_SIZE - 6u ||
			   lSegmentSize > (size_t)MAX_DISK_SIZE - 6u - lSize)
			{
				return 0;
			}

			lSize += 6u + lSegmentSize;
			pCurrent += lSegmentSize;
			lFoundSegment = 1;
		}
	}

	if(!lFoundSegment)
	{
		return 0;
	}

	*pNormalizedSize = (u32)lSize;
	return 1;
}

static int XexNormalize(const u8 *pXexData, u32 lXexSize, u8 *pNormalizedData, u32 lNormalizedSize)
{
	int lFoundSegment = 0;
	const u8 *pCurrent;
	const u8 *pEnd;
	size_t lOutIndex = 0;

	if(pXexData == NULL || pNormalizedData == NULL)
	{
		return 0;
	}
	if(lXexSize > MAX_DISK_SIZE || lNormalizedSize > MAX_DISK_SIZE)
	{
		return 0;
	}

	pCurrent = pXexData;
	pEnd = pXexData + lXexSize;

	while(pCurrent < pEnd)
	{
		while((size_t)(pEnd - pCurrent) >= 2u &&
			  pCurrent[0] == 0xFF &&
			  pCurrent[1] == 0xFF)
		{
			pCurrent += 2;
		}

		if(pCurrent >= pEnd)
		{
			break;
		}

		if((size_t)(pEnd - pCurrent) < 4u)
		{
			break;
		}

		{
			u8 aSegmentHeader[6];
			u8 cStartLo = pCurrent[0];
			u8 cStartHi = pCurrent[1];
			u8 cEndLo = pCurrent[2];
			u8 cEndHi = pCurrent[3];
			u16 sStart = (u16)(cStartLo + (cStartHi << 8));
			u16 sEnd = (u16)(cEndLo + (cEndHi << 8));
			size_t lSegmentSize;

			if(sEnd < sStart)
			{
				return 0;
			}

			lSegmentSize = (size_t)(sEnd - sStart) + 1u;
			pCurrent += 4;

			if(lSegmentSize > (size_t)(pEnd - pCurrent))
			{
				return 0;
			}

			if(lOutIndex > (size_t)lNormalizedSize)
			{
				return 0;
			}
			if(((size_t)lNormalizedSize - lOutIndex) < 6u)
			{
				return 0;
			}
			if((lOutIndex + 5u) >= (size_t)lNormalizedSize)
			{
				return 0;
			}

			aSegmentHeader[0] = 0xFF;
			aSegmentHeader[1] = 0xFF;
			aSegmentHeader[2] = cStartLo;
			aSegmentHeader[3] = cStartHi;
			aSegmentHeader[4] = cEndLo;
			aSegmentHeader[5] = cEndHi;
			memcpy(pNormalizedData + lOutIndex, aSegmentHeader, sizeof(aSegmentHeader));
			lOutIndex += 6;

			if(lSegmentSize > ((size_t)lNormalizedSize - lOutIndex))
			{
				return 0;
			}

			memcpy(pNormalizedData + lOutIndex, pCurrent, lSegmentSize);
			lOutIndex += lSegmentSize;
			pCurrent += lSegmentSize;
			lFoundSegment = 1;
		}
	}

	return lFoundSegment && lOutIndex == (size_t)lNormalizedSize;
}

static int XexToAtr(u8 *pDisk, u32 *pDiskSize, u8 *pXexData, u32 lXexSize)
{
	u32 lNormalizedSize;
	u8 *pNormalizedData;
	u16 sBootBufferAddress;
	u32 lDataSectors;
	u32 lTotalDataBytes;
	u32 lParagraphs;
	XexAtrHeader_t *pHeader;

	if(!XexGetNormalizedSize(pXexData, lXexSize, &lNormalizedSize))
	{
		return 0;
	}

	lDataSectors = (lNormalizedSize + 127) / 128;
	lTotalDataBytes = 16 + 384 + lDataSectors * 128;

	if(lTotalDataBytes > MAX_DISK_SIZE)
	{
		return 0;
	}

	pNormalizedData = (u8 *)malloc(lNormalizedSize);

	if(!pNormalizedData)
	{
		return 0;
	}

	if(!XexNormalize(pXexData, lXexSize, pNormalizedData, lNormalizedSize))
	{
		free(pNormalizedData);
		return 0;
	}

	if(XexSegmentOverlapsRange(
		   pNormalizedData,
		   lNormalizedSize,
		   (u16)XEX_BOOT_LOADER_RESERVED_START,
		   (u16)XEX_BOOT_LOADER_RESERVED_END))
	{
		free(pNormalizedData);
		return 0;
	}

	if(!XexChooseBootSectorBuffer(pNormalizedData, lNormalizedSize, &sBootBufferAddress))
	{
		free(pNormalizedData);
		return 0;
	}

	lParagraphs = (lTotalDataBytes - 16) / 16;

	memset(pDisk, 0, lTotalDataBytes);

	/* ATR header */
	pHeader = (XexAtrHeader_t *)pDisk;
	pHeader->sMagic = 0x0296;
	pHeader->sNumberOfParagraphs = (u16)(lParagraphs & 0xFFFF);
	pHeader->sSectorSize = 128;
	pHeader->sNumberOfParagraphsHigh = (u16)(lParagraphs >> 16);

	/* Boot sectors 1-3 at offset 16 (384 bytes) */
	memcpy(pDisk + 16, aXexBootLoader, sizeof(aXexBootLoader));
	if(!XexPatchBootLoaderBuffer(pDisk + 16, sizeof(aXexBootLoader), sBootBufferAddress))
	{
		free(pNormalizedData);
		return 0;
	}

	/* XEX data starting at sector 4 = offset 16 + 384 */
	memcpy(pDisk + 16 + 384, pNormalizedData, lNormalizedSize);

	*pDiskSize = lTotalDataBytes;
	free(pNormalizedData);
	return 1;
}

#define FIRST_VISIBLE_LINE 8
#define LAST_VISIBLE_LINE 247

#define PRIO_BKG 0x00
#define PRIO_PF0 0x01
#define PRIO_PF1 0x02
#define PRIO_PF2 0x04
#define PRIO_PF3 0x08
#define PRIO_PM0 0x10
#define PRIO_PM1 0x20
#define PRIO_PM2 0x40
#define PRIO_PM3 0x80
#define PRIO_PMG_MASK (PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3)

#define FIXED_ADD(address, bits, value) ((address) = ((address) & ~(bits)) | (((address) + (value)) & (bits)))

#define JOYSTICK_ARROW_UP_MASK 0x01
#define JOYSTICK_ARROW_DOWN_MASK 0x02
#define JOYSTICK_ARROW_LEFT_MASK 0x04
#define JOYSTICK_ARROW_RIGHT_MASK 0x08

static void AtariIo_LogError(const char *pFormat, ...)
{
	va_list tArgs;

	va_start(tArgs, pFormat);
	if(vfprintf(stderr, pFormat, tArgs) < 0)
	{
	}
	va_end(tArgs);
}

static void AtariIo_CloseFileOrWarn(FILE *pFile, const char *pFileName)
{
	if(fclose(pFile) != 0)
	{
		AtariIo_LogError("A8E: Failed to close file %s: %s\n", pFileName, strerror(errno));
	}
}

static void AtariIo_CloseFileOrDie(FILE *pFile, const char *pFileName)
{
	if(fclose(pFile) != 0)
	{
		AtariIo_LogError("A8E: Failed to close file %s: %s\n", pFileName, strerror(errno));
		exit(1);
	}
}

static unsigned int AtariIo_GetRandomSeed(void)
{
	unsigned int lSeed = 0xA8E1u;
	FILE *pRandomFile = fopen("/dev/urandom", "rb");

	if(pRandomFile != NULL)
	{
		if(fread(&lSeed, sizeof(lSeed), 1, pRandomFile) != 1)
		{
			lSeed = 0xA8E1u;
		}
		AtariIo_CloseFileOrWarn(pRandomFile, "/dev/urandom");
	}

	return lSeed;
}

static void AtariIo_FatalMissingRom(const char *pRomFileName)
{
	AtariIo_LogError("A8E: ROM file not found: %s (%s)\n", pRomFileName, strerror(errno));
	AtariIo_LogError("A8E needs the ROM files ATARIBAS.ROM and ATARIXL.ROM in the current working directory.\n");
	exit(1);
}

static void AtariIo_ReadRomOrDie(FILE *pFile, const char *pRomFileName, void *pBuffer, size_t lSize)
{
	size_t lBytesRead = fread(pBuffer, 1, lSize, pFile);
	if(lBytesRead != lSize)
	{
		if(ferror(pFile))
		{
			AtariIo_LogError("A8E: Failed to read ROM file %s: %s\n", pRomFileName, strerror(errno));
		}
		else
			AtariIo_LogError("A8E: ROM file too small: %s\n", pRomFileName);
		exit(1);
	}
}

static void AtariIoQueueKeyCode(_6502_Context_t *pContext, IoData_t *pIoData, u8 cKeyCode)
{
	RAM[IO_STIMER_KBCODE] = cKeyCode;
	Pokey_RaiseIrq(pContext, IRQ_OTHER_KEY_PRESSED);
	pIoData->lKeyPressCounter++;
	RAM[IO_SKCTL_SKSTAT] &= ~0x04;
}

/* SKSTAT bit 2 stays low while any key is held (AHRM 5.8). */
static void AtariIoReleaseKeyCode(_6502_Context_t *pContext, IoData_t *pIoData)
{
	if(pIoData->lKeyPressCounter > 0)
	{
		pIoData->lKeyPressCounter--;
	}

	if(pIoData->lKeyPressCounter == 0)
	{
		RAM[IO_SKCTL_SKSTAT] |= 0x04;
	}
}

static void AtariIoResetJoystickArrowState(_6502_Context_t *pContext, IoData_t *pIoData)
{
	pIoData->cJoystickArrowMask = 0;
	RAM[IO_PORTA] |= 0x0f;
}

/* The XL Reset key drives the reset lines of the 6502, ANTIC and the PIA
   (AHRM 2.4). ANTIC clears NMIEN and DMACTL (AHRM 4.1), and the PIA reset
   maps the OS ROM back in, so the 6502 fetches the OS reset vector even when
   a program had banked the OS out. RAM is left alone (warm reset). */
static void AtariIoWarmReset(_6502_Context_t *pContext, IoData_t *pIoData)
{
	AtariIoResetJoystickArrowState(pContext, pIoData);
	SRAM[IO_NMIEN] = 0x00;
	SRAM[IO_DMACTL] = 0x00;
	AtariIoResetNmiEnableTiming(pContext);
	Pia_Reset(pContext);
	_6502_Reset(pContext);
}

/* Shift+arrow sends an Atari cursor key (Ctrl + - = + *, AHRM 5.8 Table 11)
   instead of moving the joystick. The arrow mask bits match the PORTA bits. */
static void AtariIoPressArrow(_6502_Context_t *pContext, IoData_t *pIoData, u16 sMod, u8 cArrowMask, u8 cCursorKeyCode)
{
	if(sMod & KMOD_SHIFT)
	{
		pIoData->cCursorKeyArrowMask |= cArrowMask;
		AtariIoQueueKeyCode(pContext, pIoData, cCursorKeyCode | 0x80);
	}
	else
	{
		RAM[IO_PORTA] &= ~cArrowMask;
		pIoData->cJoystickArrowMask |= cArrowMask;
	}
}

static void AtariIoReleaseArrow(_6502_Context_t *pContext, IoData_t *pIoData, u8 cArrowMask)
{
	if(pIoData->cJoystickArrowMask & cArrowMask)
	{
		RAM[IO_PORTA] |= cArrowMask;
	}
	pIoData->cJoystickArrowMask &= ~cArrowMask;

	if(pIoData->cCursorKeyArrowMask & cArrowMask)
	{
		pIoData->cCursorKeyArrowMask &= ~cArrowMask;
		AtariIoReleaseKeyCode(pContext, pIoData);
	}
}

typedef struct
{
	u32 lNumberOfLines;
	u32 lPixelsPerByte;
	void (*DrawFunction)(_6502_Context_t *);
} AnticModeInfo_t;

typedef struct
{
	u16 sAddress;
	u8 cDefaultValueWrite;
	u8 cDefaultValueRead;
	u8 *(*AccessFunction)(_6502_Context_t *, u8 *);
} IoInitValue_t;

/********************************************************************
*
*
* Variablen
*
*
********************************************************************/

extern u8 m_cConsolHack;

static void AtariIo_DrawLineMode2(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode3(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode4(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode5(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode6(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode7(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode8(_6502_Context_t *pContext);
static void AtariIo_DrawLineMode9(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeA(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeB(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeC(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeD(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeE(_6502_Context_t *pContext);
static void AtariIo_DrawLineModeF(_6502_Context_t *pContext);
static void AtariIo_CycleTimedEvent(_6502_Context_t *pContext);
static void AtariIo_DrawPlayerMissilesClock(_6502_Context_t *pContext);

#define ACTIVE_LINE_HSYNC_PIXELS 24u
#define ACTIVE_LINE_COLOR_BURST_CYCLES 6u
#define NORMAL_PLAYFIELD_START_X_PIXELS 96
#define NORMAL_PLAYFIELD_WIDTH_PIXELS 320
#define PMG_POSITION_BIAS_PIXELS 0u
#define REFRESH_FIRST_CYCLE 25u
#define REFRESH_LAST_CYCLE 57u
#define REFRESH_INTERVAL_CYCLE 4u
/* Mapped-mode DMA uses the bitmap tap of the DMA clock, two cycles after the
 * character-name slot the render loop runs on (AHRM 4.12, 4.14: normal width
 * fetches start on cycle 20). The pixels stay where they are. */
#define BITMAP_DMA_OFFSET 2u
#define DISPLAY_LIST_INSTRUCTION_CYCLE 1u
#define DISPLAY_LIST_ADDRESS_CYCLE_0 6u
#define DISPLAY_LIST_ADDRESS_CYCLE_1 7u

typedef struct
{
	u32 lLeftBorderCycles;
	u32 lPlayfieldCycles;
	u32 lRightBorderCycles;
	u32 lScrollPixelOffset;
	u32 lBytesPerLine;
	u32 lPlayfieldPixelWidth;
	u32 lLeftBorderStartX;
	u32 lPlayfieldStartX;
} ActiveLineGeometry_t;

static u32 AtariIo_CurrentLineCycle(const IoData_t *pIoData, u32 lCycleOffset)
{
	return (u32)(pIoData->llCycle - pIoData->llDisplayListFetchCycle) + lCycleOffset;
}

static u32 AtariIo_PmgStartX(u8 cHpos)
{
	return (u32)cHpos * 2u + PMG_POSITION_BIAS_PIXELS;
}

static u8 AtariIo_PlayfieldDmaAllowedAtCycle(_6502_Context_t *pContext, u32 lCycleOffset)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cDmactl = SRAM[IO_DMACTL];

	if((cDmactl & 0x20) == 0 || (cDmactl & 0x03) == 0)
	{
		return 0;
	}

	return AtariIo_CurrentLineCycle(pIoData, lCycleOffset) <= 105u;
}

/* ANTIC DMA read. With extended memory ANTIC may see other memory than the
   CPU at $4000-$7FFF (AHRM 2.7). */
static u8 AtariIo_AnticRead(_6502_Context_t *pContext, u16 sAddress)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pIoData->pAnticWindow != NULL && (sAddress & 0xc000) == 0x4000)
	{
		return pIoData->pAnticWindow[sAddress & 0x3fff];
	}

	return RAM[sAddress];
}

static u8 AtariIo_ReadVirtualPlayfieldBus(_6502_Context_t *pContext, u32 lCycleOffset)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u32 lCycleInLine = AtariIo_CurrentLineCycle(pIoData, lCycleOffset);
	u16 sBusAddress = pContext->AccessFunction ? pContext->sAccessAddress : CPU.pc;

	if(lCycleInLine == 106u && pIoData->tDrawLineData.cRefreshDmaPending)
	{
		return 0xff;
	}

	return RAM[sBusAddress];
}

static void AtariIo_SchedulePlayfieldDma(_6502_Context_t *pContext, u32 lCycleOffset, u32 lCycles)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u32 lCycleInLine = AtariIo_CurrentLineCycle(pIoData, lCycleOffset);

	if(!AtariIo_PlayfieldDmaAllowedAtCycle(pContext, lCycleOffset) ||
	   lCycleInLine >= CYCLES_PER_LINE)
	{
		return;
	}

	pIoData->tDrawLineData.aScheduledPlayfieldDma[lCycleInLine] =
		(u8)MIN(
			255u,
			(u32)pIoData->tDrawLineData.aScheduledPlayfieldDma[lCycleInLine] + lCycles);
}

static u8 AtariIo_FetchBufferedDisplayByte(_6502_Context_t *pContext, u8 cBufferIndex, u32 lCycleOffset)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cIndex = cBufferIndex % 48u;
	u8 cValue;

	if(pIoData->bFirstRowScanline)
	{
		if(AtariIo_PlayfieldDmaAllowedAtCycle(pContext, lCycleOffset))
		{
			cValue = AtariIo_AnticRead(pContext, pIoData->tDrawLineData.sDisplayMemoryAddress);
			AtariIo_SchedulePlayfieldDma(pContext, lCycleOffset, 1);
		}
		else
		{
			cValue = AtariIo_ReadVirtualPlayfieldBus(pContext, lCycleOffset);
		}

		pIoData->tDrawLineData.aPlayfieldLineBuffer[cIndex] = cValue;
	}
	else
	{
		cValue = pIoData->tDrawLineData.aPlayfieldLineBuffer[cIndex];
	}

	FIXED_ADD(pIoData->tDrawLineData.sDisplayMemoryAddress, 0x0fff, 1);

	return cValue;
}

static u8 AtariIo_FetchUnbufferedDisplayByte(_6502_Context_t *pContext, u16 sAddress, u32 lCycleOffset)
{
	if(AtariIo_PlayfieldDmaAllowedAtCycle(pContext, lCycleOffset))
	{
		AtariIo_SchedulePlayfieldDma(pContext, lCycleOffset, 1);
		return AtariIo_AnticRead(pContext, sAddress);
	}

	return AtariIo_ReadVirtualPlayfieldBus(pContext, lCycleOffset);
}

/* Loads one player latch unless GRACTL or VDELAY masks it. */
static int AtariIo_LoadPmgPlayer(
	_6502_Context_t *pContext,
	u16 sRegister,
	u16 sAddress,
	u8 cReceive,
	u8 cVdelayHeld,
	u8 cVdelayBit)
{
	if(cReceive && (cVdelayHeld & cVdelayBit) == 0)
	{
		SRAM[sRegister] = AtariIo_AnticRead(pContext, sAddress);
	}
	return 1;
}

static u16 AtariIo_PmgFetchAddress(u16 usPmbaseHi, u8 cHires, u32 lDisplayLine, u16 usOffset)
{
	u16 usBase = cHires ? (usPmbaseHi & 0xf800) : (usPmbaseHi & 0xfc00);
	u32 lLineIndex = cHires ? lDisplayLine : (lDisplayLine >> 1);

	return (u16)(usBase + usOffset + (u16)lLineIndex);
}

/* Player/missile DMA runs on scan lines 8-247 only (AHRM 4.13). ANTIC always
 * takes the bus cycle; GRACTL and VDELAY only decide whether GTIA loads the
 * data. VDELAY masks the load on even scan lines per object: bits 0-3 for
 * missiles 0-3, bits 4-7 for players 0-3 (AHRM 6.5, 14.3). */
static int AtariIo_FetchPmgDmaCycle(_6502_Context_t *pContext, u32 lCycleInLine, u32 lDisplayLine)
{
	u8 cDmactl = SRAM[IO_DMACTL];
	u8 cPmDmaPlayers = (cDmactl & 0x08) != 0;
	// Missile DMA stays active when player DMA is enabled.
	u8 cPmDmaMissiles = ((cDmactl & 0x04) != 0) || cPmDmaPlayers;
	u8 cPmReceivePlayers = (SRAM[IO_GRACTL] & 0x02) != 0;
	u8 cPmReceiveMissiles = (SRAM[IO_GRACTL] & 0x01) != 0;

	if(lDisplayLine < 8 || lDisplayLine >= 248) return 0;
	if(!cPmDmaPlayers && !cPmDmaMissiles) return 0;

	u16 usPmbaseHi = ((u16)SRAM[IO_PMBASE]) << 8;
	u8 cHires = (cDmactl & 0x10) != 0;
	/* VDELAY bits whose objects keep their old latch on this scan line. */
	u8 cVdelayHeld = (lDisplayLine & 0x01) ? 0 : SRAM[IO_VDELAY];

	if(lCycleInLine == 0 && cPmDmaMissiles) {
		if(cPmReceiveMissiles) {
			/* Each missile has its own 2-bit field and VDELAY bit. */
			u8 cKeepMask = 0;
			u8 cData = AtariIo_AnticRead(pContext, AtariIo_PmgFetchAddress(usPmbaseHi, cHires, lDisplayLine, cHires ? 768u : 384u));

			if(cVdelayHeld & 0x01) cKeepMask |= 0x03;
			if(cVdelayHeld & 0x02) cKeepMask |= 0x0c;
			if(cVdelayHeld & 0x04) cKeepMask |= 0x30;
			if(cVdelayHeld & 0x08) cKeepMask |= 0xc0;
			SRAM[IO_GRAFM_TRIG1] = (u8)((SRAM[IO_GRAFM_TRIG1] & cKeepMask) | (cData & ~cKeepMask));
		}
		return 1;
	}
	if(cPmDmaPlayers) {
		if(lCycleInLine == 2)
			return AtariIo_LoadPmgPlayer(pContext, IO_GRAFP0_P1PL, AtariIo_PmgFetchAddress(usPmbaseHi, cHires, lDisplayLine, cHires ? 1024u : 512u), cPmReceivePlayers, cVdelayHeld, 0x10);
		if(lCycleInLine == 3)
			return AtariIo_LoadPmgPlayer(pContext, IO_GRAFP1_P2PL, AtariIo_PmgFetchAddress(usPmbaseHi, cHires, lDisplayLine, cHires ? 1280u : 640u), cPmReceivePlayers, cVdelayHeld, 0x20);
		if(lCycleInLine == 4)
			return AtariIo_LoadPmgPlayer(pContext, IO_GRAFP2_P3PL, AtariIo_PmgFetchAddress(usPmbaseHi, cHires, lDisplayLine, cHires ? 1536u : 768u), cPmReceivePlayers, cVdelayHeld, 0x40);
		if(lCycleInLine == 5)
			return AtariIo_LoadPmgPlayer(pContext, IO_GRAFP3_TRIG0, AtariIo_PmgFetchAddress(usPmbaseHi, cHires, lDisplayLine, cHires ? 1792u : 896u), cPmReceivePlayers, cVdelayHeld, 0x80);
	}
	return 0;
}

static void AtariIo_DrawClockAction(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llLineStartCycle = pIoData->llDisplayListFetchCycle;
	u32 lCycleInLine = (u32)(pIoData->llCycle - llLineStartCycle);
	u8 cPlayfieldDmaStealCount =
		(lCycleInLine < CYCLES_PER_LINE)
			? pIoData->tDrawLineData.aScheduledPlayfieldDma[lCycleInLine]
			: 0;
	u8 cDidRefreshDma = 0;

	pIoData->tDrawLineData.cPlayfieldDmaStealCount = cPlayfieldDmaStealCount;

	if(lCycleInLine >= 111u)
	{
		u32 lCurrentDisplayLine = pIoData->tVideoData.lCurrentDisplayLine;
		u32 lNextDisplayLine = lCurrentDisplayLine + 1;
		/* AHRM 4.10: cycle 111 of the last line reads $9C (PAL) or $83 (NTSC). */
		if(lCurrentDisplayLine == pIoData->lLinesPerScreen - 1u &&
		   lCycleInLine == 111u)
		{
			RAM[IO_VCOUNT] = (u8)((pIoData->lLinesPerScreen >> 1) & 0xff);
		}
		else
		{
			if(lNextDisplayLine >= pIoData->lLinesPerScreen)
			{
				lNextDisplayLine = 0;
			}
			RAM[IO_VCOUNT] = (u8)((lNextDisplayLine >> 1) & 0xff);
		}
	}

	/* AHRM 4.8: a VSCROL write affects whether the DLI fires on this
	 * scanline only through cycle 5, so the exit-line DLI decision is
	 * evaluated once the beam reaches cycle 6.
	 */
	if(lCycleInLine == 6 && pIoData->bModeLineExitDli &&
	   pIoData->cModeLineRowCounter == (SRAM[IO_VSCROL] & 0x0f))
	{
		pIoData->llDliCycle = llLineStartCycle + DLI_HORIZONTAL_OFFSET;
		AtariIoCycleTimedEventUpdate(pContext);
	}

	/* AHRM 4.7: the final row of a scrolled region is determined by the
	 * VSCROL value as of cycle 108, so the comparison latches once the
	 * beam reaches cycle 109.
	 */
	if(lCycleInLine == 109 && pIoData->bModeLineScrollExit)
	{
		pIoData->bModeLineEndsThisLine =
			(pIoData->cModeLineRowCounter == (SRAM[IO_VSCROL] & 0x0f));
	}

	if(lCycleInLine == 0 || (lCycleInLine >= 2 && lCycleInLine <= 5))
	{
		if(AtariIo_FetchPmgDmaCycle(pContext, lCycleInLine, pIoData->tVideoData.lCurrentDisplayLine))
		{
			pContext->llCycleCounter++;
		}
	}

	if(cPlayfieldDmaStealCount)
	{
		pContext->llCycleCounter += cPlayfieldDmaStealCount;
	}

	if(pIoData->tDrawLineData.cDisplayListInstructionDmaPending &&
	   lCycleInLine == DISPLAY_LIST_INSTRUCTION_CYCLE)
	{
		pContext->llCycleCounter++;
		pIoData->tDrawLineData.cDisplayListInstructionDmaPending = 0;
	}

	if(pIoData->tDrawLineData.cDisplayListAddressDmaRemaining &&
	   (lCycleInLine == DISPLAY_LIST_ADDRESS_CYCLE_0 ||
		lCycleInLine == DISPLAY_LIST_ADDRESS_CYCLE_1))
	{
		pContext->llCycleCounter++;
		pIoData->tDrawLineData.cDisplayListAddressDmaRemaining--;
	}

	if(pIoData->tDrawLineData.cRefreshDmaPending &&
	   cPlayfieldDmaStealCount == 0)
	{
		pContext->llCycleCounter++;
		pIoData->tDrawLineData.cRefreshDmaPending = 0;
		cDidRefreshDma = 1;
	}

	if(!cDidRefreshDma &&
	   lCycleInLine >= REFRESH_FIRST_CYCLE &&
	   lCycleInLine <= REFRESH_LAST_CYCLE &&
	   ((lCycleInLine - REFRESH_FIRST_CYCLE) % REFRESH_INTERVAL_CYCLE) == 0)
	{
		if(cPlayfieldDmaStealCount == 0)
		{
			pContext->llCycleCounter++;
		}
		else if(!pIoData->tDrawLineData.cRefreshDmaPending)
		{
			/* Only one refresh cycle may be deferred; further blocked
			 * refresh slots while pending are dropped.
			 */
			pIoData->tDrawLineData.cRefreshDmaPending = 1;
		}
	}

	if(pContext->llIoBeamTimedEventCycle <= pIoData->llCycle ||
	   pContext->llIoMasterTimedEventCycle <= pContext->llCycleCounter)
	{
		AtariIo_CycleTimedEvent(pContext);
	}
	if(pIoData->bInDrawLine)
	{
		AtariIo_DrawPlayerMissilesClock(pContext);
	}
	if(pContext->llCycleCounter < pIoData->llCycle)
	{
		_6502_Execute(pContext);
	}
	pIoData->llCycle++;
}

#ifdef A8E_ENABLE_TEST_PROBES
void AtariIoTimingProbeStepClock(_6502_Context_t *pContext)
{
	AtariIo_DrawClockAction(pContext);
}

u8 AtariIoTimingProbeFetchBufferedDisplayByte(
	_6502_Context_t *pContext,
	u8 cBufferIndex,
	u32 lCycleOffset)
{
	return AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex, lCycleOffset);
}

u8 AtariIoTimingProbeFetchUnbufferedDisplayByte(
	_6502_Context_t *pContext,
	u16 sAddress,
	u32 lCycleOffset)
{
	return AtariIo_FetchUnbufferedDisplayByte(pContext, sAddress, lCycleOffset);
}
#endif

/* GTIA modes 9/11: remembers the raw 4-bit pixel of the next two color clocks
 * for the fifth-player mix in AtariIo_ResolvePriorityClock (AHRM 6.9). */
static void AtariIo_RecordGtiaPixel(IoData_t *pIoData, u8 cPixel)
{
	u32 lClock = (u32)(pIoData->tDrawLineData.pPriorityData -
		(pIoData->tVideoData.pPriorityData +
		 pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE)) >> 1;

	if(lClock + 1 < sizeof(pIoData->tDrawLineData.aGtiaPixels))
	{
		pIoData->tDrawLineData.aGtiaPixels[lClock] = cPixel & 0x0f;
		pIoData->tDrawLineData.aGtiaPixels[lClock + 1] = cPixel & 0x0f;
	}
}

static AnticModeInfo_t m_aAnticModeInfoTable[16] =
	{
		{0, 0, NULL},
		{0, 0, NULL},
		{8, 8, AtariIo_DrawLineMode2},
		{10, 8, AtariIo_DrawLineMode3},
		{8, 8, AtariIo_DrawLineMode4},
		{16, 8, AtariIo_DrawLineMode5},
		{8, 16, AtariIo_DrawLineMode6},
		{16, 16, AtariIo_DrawLineMode7},
		{8, 32, AtariIo_DrawLineMode8},
		{4, 32, AtariIo_DrawLineMode9},
		{4, 16, AtariIo_DrawLineModeA},
		{2, 16, AtariIo_DrawLineModeB},
		{1, 16, AtariIo_DrawLineModeC},
		{2, 8, AtariIo_DrawLineModeD},
		{1, 8, AtariIo_DrawLineModeE},
		{1, 8, AtariIo_DrawLineModeF},
};

static void AtariIoAdvanceDisplayMemoryRow(IoData_t *pIoData)
{
	FIXED_ADD(pIoData->sDisplayMemoryAddress, 0x0fff, pIoData->tDrawLineData.lBytesPerLine);
}

/* AHRM 4.4: a CHBASE write takes effect 2 color clocks after the bus write.
 * Character renderers poll this per output cycle so mid-scanline DLI writes
 * switch the character set at the correct beam position.  Direct SRAM pokes
 * (test probes) are picked up with the same 2-cycle delay.
 */
static u8 AtariIo_CurrentChbaseRegister(_6502_Context_t *pContext)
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

// Todo: check all true read values!
static IoInitValue_t m_aIoInitValues[] =
	{
		{IO_HPOSP0_M0PF, 0x00, 0x00, Gtia_HPOSP0_M0PF},
		{IO_HPOSP1_M1PF, 0x00, 0x00, Gtia_HPOSP1_M1PF},
		{IO_HPOSP2_M2PF, 0x00, 0x00, Gtia_HPOSP2_M2PF},
		{IO_HPOSP3_M3PF, 0x00, 0x00, Gtia_HPOSP3_M3PF},
		{IO_HPOSM0_P0PF, 0x00, 0x00, Gtia_HPOSM0_P0PF},
		{IO_HPOSM1_P1PF, 0x00, 0x00, Gtia_HPOSM1_P1PF},
		{IO_HPOSM2_P2PF, 0x00, 0x00, Gtia_HPOSM2_P2PF},
		{IO_HPOSM3_P3PF, 0x00, 0x00, Gtia_HPOSM3_P3PF},
		{IO_SIZEP0_M0PL, 0x00, 0x00, Gtia_SIZEP0_M0PL},
		{IO_SIZEP1_M1PL, 0x00, 0x00, Gtia_SIZEP1_M1PL},
		{IO_SIZEP2_M2PL, 0x00, 0x00, Gtia_SIZEP2_M2PL},
		{IO_SIZEP3_M3PL, 0x00, 0x00, Gtia_SIZEP3_M3PL},
		{IO_SIZEM_P0PL, 0x00, 0x00, Gtia_SIZEM_P0PL},
		{IO_GRAFP0_P1PL, 0x00, 0x00, Gtia_GRAFP0_P1PL},
		{IO_GRAFP1_P2PL, 0x00, 0x00, Gtia_GRAFP1_P2PL},
		{IO_GRAFP2_P3PL, 0x00, 0x00, Gtia_GRAFP2_P3PL},
		{IO_GRAFP3_TRIG0, 0x00, 0x01, Gtia_GRAFP3_TRIG0},
		{IO_GRAFM_TRIG1, 0x00, 0x01, Gtia_GRAFM_TRIG1},
		{IO_COLPM0_TRIG2, 0x00, 0x01, Gtia_COLPM0_TRIG2},
		{IO_COLPM1_TRIG3, 0x00, 0x00, Gtia_COLPM1_TRIG3}, /* no cartridge: TRIG3 reads 0 (AHRM 2.8) */
		{IO_COLPM2_PAL, 0x00, 0x01, Gtia_COLPM2_PAL},
		{IO_COLPM3, 0x00, 0x0f, Gtia_COLPM3},
		{IO_COLPF0, 0x00, 0x0f, Gtia_COLPF0},
		{IO_COLPF1, 0x00, 0x0f, Gtia_COLPF1},
		{IO_COLPF2, 0x00, 0x0f, Gtia_COLPF2},
		{IO_COLPF3, 0x00, 0x0f, Gtia_COLPF3},
		{IO_COLBK, 0x00, 0x0f, Gtia_COLBK},
		{IO_PRIOR, 0x00, 0x0f, Gtia_PRIOR}, /* write-only GTIA slots read $0F (AHRM 6.1, Table 13) */
		{IO_VDELAY, 0x00, 0x0f, Gtia_VDELAY},
		{IO_GRACTL, 0x00, 0x0f, Gtia_GRACTL},
		{IO_HITCLR, 0x00, 0x0f, Gtia_HITCLR},
		{IO_CONSOL, 0x00, 0x07, Gtia_CONSOL},

		{IO_AUDF1_POT0, 0x00, 0xff, Pokey_AUDF1_POT0},
		{IO_AUDC1_POT1, 0x00, 0xff, Pokey_AUDC1_POT1},
		{IO_AUDF2_POT2, 0x00, 0xff, Pokey_AUDF2_POT2},
		{IO_AUDC2_POT3, 0x00, 0xff, Pokey_AUDC2_POT3},
		{IO_AUDF3_POT4, 0x00, 0xff, Pokey_AUDF3_POT4},
		{IO_AUDC3_POT5, 0x00, 0xff, Pokey_AUDC3_POT5},
		{IO_AUDF4_POT6, 0x00, 0xff, Pokey_AUDF4_POT6},
		{IO_AUDC4_POT7, 0x00, 0xff, Pokey_AUDC4_POT7},
		{IO_AUDCTL_ALLPOT, 0x00, 0xff, Pokey_AUDCTL_ALLPOT},
		{IO_STIMER_KBCODE, 0x00, 0xff, Pokey_STIMER_KBCODE},
		{IO_SKREST_RANDOM, 0x00, 0xff, Pokey_SKREST_RANDOM},
		{IO_POTGO, 0x00, 0xff, Pokey_POTGO},
		{IO_SEROUT_SERIN, 0x00, 0xff, Pokey_SEROUT_SERIN},
		{IO_IRQEN_IRQST, 0x00, 0xf7, Pokey_IRQEN_IRQST}, /* serial output idle: bit 3 reads 0 (AHRM 14.4) */
		{IO_SKCTL_SKSTAT, 0x00, 0xff, Pokey_SKCTL_SKSTAT},

		{IO_PORTA, 0x00, 0xff, Pia_PORTA}, /* ORA is $00 after reset (AHRM 14.5) */
		{IO_PORTB, 0xff, 0xff, Pia_PORTB},
		{IO_PACTL, 0x00, 0x00, Pia_PACTL},
		{IO_PBCTL, 0x00, 0x00, Pia_PBCTL},

		{IO_DMACTL, 0x00, 0xff, Antic_DMACTL},
		{IO_CHACTL, 0x00, 0xff, Antic_CHACTL},
		{IO_DLISTL, 0x00, 0xff, Antic_DLISTL},
		{IO_DLISTH, 0x00, 0xff, Antic_DLISTH},
		{IO_HSCROL, 0x00, 0xff, Antic_HSCROL},
		{IO_VSCROL, 0x00, 0xff, Antic_VSCROL},
		{IO_PMBASE, 0x00, 0xff, Antic_PMBASE},
		{IO_CHBASE, 0x00, 0xff, Antic_CHBASE},
		{IO_WSYNC, 0x00, 0xff, Antic_WSYNC},
		{IO_VCOUNT, 0x00, 0x00, Antic_VCOUNT},
		{IO_PENH, 0x00, 0xff, Antic_PENH},
		{IO_PENV, 0x00, 0xff, Antic_PENV},
		{IO_NMIEN, 0x00, 0xff, Antic_NMIEN},
		{IO_NMIRES_NMIST, 0x00, 0x1f, Antic_NMIRES_NMIST}, /* NMIST bits 4-0 read 1 (AHRM 14.6) */

		{0, 0, 0, NULL}};

static SDL_Color m_aAtariColors[256];

static u8 m_aKeyCodeTable[512] =
	{
		255, 255, 255, 255, 255, 255, 255, 255, /*   0 */
		52, 44, 255, 255, 255, 12, 255, 255, /*   8 */
		255, 255, 255, 255, 255, 255, 255, 255, /*  16 */
		255, 255, 255, 28, 255, 255, 255, 255, /*  24 (27 = Esc) */
		33, 255, 255, 255, 255, 255, 255, 6, /*  32 */
		255, 255, 255, 255, 32, 54, 34, 38, /*  40 */
		50, 31, 30, 26, 24, 29, 27, 51, /*  48 */
		53, 48, 255, 2, 255, 55, 255, 255, /*  56 */

		255, 255, 255, 255, 255, 255, 255, 255, /*  64 */
		255, 255, 255, 255, 255, 255, 255, 255, /*  72 */
		255, 255, 255, 255, 255, 255, 255, 255, /*  80 */
		255, 255, 255, 14, 7, 15, 255, 255, /*  88 */
		28, 63, 21, 18, 58, 42, 56, 61, /*  96 */
		57, 13, 1, 5, 0, 37, 35, 8, /* 104 */
		10, 47, 40, 62, 45, 11, 16, 46, /* 112 */
		22, 43, 23, 255, 255, 255, 255, 255, /* 120 */

		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,

		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,

		255, 255, 255, 255, 255, 255, 255, 255, /* 256 */
		255, 255, 255, 255, 255, 255, 255, 255, /* 264 */
		255, 255, 255, 255, 255, 255, 255, 255, /* 272 */
		255, 255, 17, 255, 255, 255, 255, 60, /* 280 */
		39, 255, 255, 255, 255, 255, 255, 255, /* 288 */
		255, 255, 255, 255, 255, 60, 255, 255, /* 296 */
		255, 255, 255, 255, 255, 255, 255, 255, /* 304 */
		255, 255, 255, 255, 255, 255, 255, 255, /* 312 */

		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,

		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,

		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255};

/********************************************************************
*
*
* Funktionen
*
*
********************************************************************/

#define ANGLE_STEP (360.0 / 15.0)
#define ANGLE_START (ANGLE_STEP * 6.0)

#define CONTRAST 1.0
#define BRIGHTNESS 0.9

static void AtariIo_CreatePalette(AtariVideoStandard_t eVideoStandard)
{
	u32 lHue;
	u32 lLum;
	double dAngle;
	double dR;
	double dG;
	double dB;
	double dY;
	double dS;

	double aHueAngleTable[16] =
		{
			0.0, // 0
			163.0, // 1
			150.0, // 2
			109.0, // 3
			42.0, // 4
			17.0, // 5
			-3.0, // 6
			-14.0, // 7
			-26.0, // 8
			-53.0, // 9
			-80.0, // 10
			-107.0, // 11
			-134.0, // 12
			-161.0, // 13
			-188.0, // 14
			-197.0, // 15
		};

	for(lLum = 0; lLum < 16; lLum++)
	{
		for(lHue = 0; lHue < 16; lHue++)
		{
			if(lHue == 0)
			{
				dS = 0.0;
				dY = (lLum / 15.0) * CONTRAST;
			}
			else
			{
				dS = 0.5;
				dY = ((lLum + BRIGHTNESS) / (15.0 + BRIGHTNESS)) * CONTRAST;
			}

			//			dAngle = (ANGLE_START - ANGLE_STEP * lHue) / 180.0 * M_PI;
			/* NTSC hues are evenly spaced phase delays from the color burst
			   at 180 degrees, typically about 24 degrees each (AHRM D.2). */
			if(eVideoStandard == ATARI_VIDEO_NTSC)
			{
				dAngle = (180.0 - 24.0 * ((double)lHue - 1.0)) / 180.0 * M_PI;
			}
			else
			{
				dAngle = aHueAngleTable[lHue] / 180.0 * M_PI;
			}

			dR = dY + dS * sin(dAngle);
			dG = dY - (27.0 / 53.0) * dS * sin(dAngle) - (10.0 / 53.0) * dS * cos(dAngle);
			dB = dY + dS * cos(dAngle);

			m_aAtariColors[lLum + lHue * 16].r = (u8)CLIP(dR * 256.0);
			m_aAtariColors[lLum + lHue * 16].g = (u8)CLIP(dG * 256.0);
			m_aAtariColors[lLum + lHue * 16].b = (u8)CLIP(dB * 256.0);
		}
	}
}

static u8 AtariIo_GetCurrentBackgroundColor(_6502_Context_t *pContext)
{
	switch(SRAM[IO_PRIOR] >> 6)
	{
	case 0:
	case 1:
		return SRAM[IO_COLBK];

	case 2:
		return SRAM[IO_COLPM0_TRIG2];

	default:
		return SRAM[IO_COLBK] & 0xf0;
	}
}

static void AtariIo_DrawBackgroundLine(
	_6502_Context_t *pContext,
	u8 *pDestination,
	u8 *pPriorityData,
	u32 lCycles)
{
	u32 i;

	for(i = 0; i < lCycles; i++)
	{
		u8 cColor = AtariIo_GetCurrentBackgroundColor(pContext);

		*pDestination++ = cColor;
		*pDestination++ = cColor;
		*pDestination++ = cColor;
		*pDestination++ = cColor;

		*pPriorityData++ = PRIO_BKG;
		*pPriorityData++ = PRIO_BKG;
		*pPriorityData++ = PRIO_BKG;
		*pPriorityData++ = PRIO_BKG;

		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_StepClockActions(_6502_Context_t *pContext, u32 lCycles)
{
	u32 i;

	for(i = 0; i < lCycles; i++)
	{
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawBackgroundClipped(
	_6502_Context_t *pContext,
	u8 *pDestination,
	u8 *pPriorityData,
	u32 lStartX,
	u32 lCycles)
{
	u32 lX = lStartX;
	u32 i;

	for(i = 0; i < lCycles; i++)
	{
		u32 lPixel;
		u8 cColor = AtariIo_GetCurrentBackgroundColor(pContext);

		for(lPixel = 0; lPixel < 4; lPixel++, lX++)
		{
			if(lX < PIXELS_PER_LINE)
			{
				if((pPriorityData[lX] & PRIO_PMG_MASK) == 0)
				{
					pDestination[lX] = cColor;
					pPriorityData[lX] = PRIO_BKG;
				}
			}
		}

		AtariIo_DrawClockAction(pContext);
	}
}

static u8 AtariIo_ComputeActiveLineGeometry(
	u8 cDisplayListCommand,
	u8 cPlayfieldWidth,
	u8 cHScroll,
	u32 lPixelsPerByte,
	ActiveLineGeometry_t *pGeometry)
{
	u32 lLeftBorderCycles = 0;
	u32 lPlayfieldCycles = 0;
	u32 lScrollPixelOffset = 0;
	u32 lCyclesPerByte;

	if(pGeometry == NULL || lPixelsPerByte == 0)
	{
		return 0;
	}

	if(cDisplayListCommand & 0x10)
	{
		lScrollPixelOffset = (cHScroll & 0x01) << 1;
	}

	switch(cPlayfieldWidth & 0x03)
	{
	case 0x01:
		if(cDisplayListCommand & 0x10)
		{
			lLeftBorderCycles = (24 + cHScroll) >> 1;
			lPlayfieldCycles = 80;
		}
		else
		{
			lLeftBorderCycles = 20;
			lPlayfieldCycles = 64;
		}
		break;

	case 0x02:
		if(cDisplayListCommand & 0x10)
		{
			lLeftBorderCycles = (8 + cHScroll) >> 1;
			lPlayfieldCycles = 96;
		}
		else
		{
			lLeftBorderCycles = 12;
			lPlayfieldCycles = 80;
		}
		break;

	case 0x03:
		if(cDisplayListCommand & 0x10)
		{
			lLeftBorderCycles = (8 + cHScroll) >> 1;
		}
		else
		{
			lLeftBorderCycles = 4;
		}
		lPlayfieldCycles = 96;
		break;

	default:
		return 0;
	}

	lCyclesPerByte = lPixelsPerByte / 4;
	if(lCyclesPerByte == 0)
	{
		return 0;
	}

	pGeometry->lLeftBorderCycles = lLeftBorderCycles;
	pGeometry->lPlayfieldCycles = lPlayfieldCycles;
	pGeometry->lRightBorderCycles =
		CYCLES_PER_LINE -
		ACTIVE_LINE_COLOR_BURST_CYCLES -
		lLeftBorderCycles -
		lPlayfieldCycles;
	pGeometry->lScrollPixelOffset = lScrollPixelOffset;
	pGeometry->lBytesPerLine = lPlayfieldCycles / lCyclesPerByte;
	pGeometry->lPlayfieldPixelWidth = lPlayfieldCycles * 4;
	pGeometry->lLeftBorderStartX =
		ACTIVE_LINE_HSYNC_PIXELS +
		lScrollPixelOffset +
		ACTIVE_LINE_COLOR_BURST_CYCLES * 4;
	pGeometry->lPlayfieldStartX =
		ACTIVE_LINE_HSYNC_PIXELS +
		lScrollPixelOffset +
		(ACTIVE_LINE_COLOR_BURST_CYCLES + lLeftBorderCycles) * 4;

	return 1;
}

static void AtariIo_FillBackgroundSpan(
	u8 *pDestination,
	u8 *pPriorityData,
	u32 lStartX,
	u32 lEndX,
	u8 cColor,
	u8 bPreservePmgPixels)
{
	const u8 cPmgPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
	u32 lClampedStart = MIN(PIXELS_PER_LINE, lStartX);
	u32 lClampedEnd = MIN(PIXELS_PER_LINE, lEndX);
	u32 lX;

	if(lClampedEnd <= lClampedStart)
	{
		return;
	}

	for(lX = lClampedStart; lX < lClampedEnd; lX++)
	{
		if(!bPreservePmgPixels || ((pPriorityData[lX] & cPmgPriorityMask) == 0))
		{
			pDestination[lX] = cColor;
			pPriorityData[lX] = PRIO_BKG;
		}
	}
}

static void AtariIo_DrawLineMode2(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cInverse;
	u8 cColor;
	u8 cColor0;
	u8 cColor1;
	u8 cPriority0;
	u8 cPriority1;

	u32 lModeLineRow = pIoData->cModeLineRowCounter & 0x0f;
	u8 cChactl = SRAM[IO_CHACTL];

	/* AHRM 4.7: mode 2 rows 10-15 repeat rows 2-7. */
	if(lModeLineRow >= 10)
		lModeLineRow -= 8;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfc00;
		u8 cPriorMode = SRAM[IO_PRIOR] >> 6;
		u8 cOutputData;

		if(cMask == 0x00)
		{
			u8 cRaw = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);
			u8 cBit7 = cRaw & 0x80;
			cCharacter = cRaw & 0x7f;

			if(lModeLineRow < 8)
			{
				u32 lRow = (cChactl & 0x04) ? (7 - lModeLineRow) : lModeLineRow;
				cData = AtariIo_FetchUnbufferedDisplayByte(pContext,
					sChbase + cCharacter * 8 + lRow, 3);
			}
			else if(cCharacter >= 0x60)
			{
				/* AHRM 4.7: rows 8-9 show descender rows 0-1, as in mode 3. */
				u32 lDescRow = lModeLineRow - 8;
				u32 lRow = (cChactl & 0x04) ? (7 - lDescRow) : lDescRow;
				cData = AtariIo_FetchUnbufferedDisplayByte(pContext,
					sChbase + cCharacter * 8 + lRow, 3);
			}
			else
			{
				/* AHRM 4.7: rows 8-9 are blank for non-descender characters. */
				cData = 0x00;
			}

			if(cBit7 && (cChactl & 0x01))
			{
				/* CHACTL bit 0: blank characters with name bit 7 set */
				cData = 0x00;
				cInverse = cChactl & 0x02 ? 0x80 : 0x00;
			}
			else
			{
				/* CHACTL bit 1: invert characters with name bit 7 set */
				cInverse = cBit7 && (cChactl & 0x02) ? 0x80 : 0x00;
			}

			cMask = 0x80;
		}

		cOutputData = cData;
		if(cInverse && cPriorMode != 0)
		{
			cOutputData ^= 0xff;
		}

		if(cPriorMode == 0)
		{
			if(cInverse)
			{
				cColor0 = (SRAM[IO_COLPF2] & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);
				cColor1 = SRAM[IO_COLPF2];
				cPriority0 = PRIO_PF1;
				cPriority1 = PRIO_PF2;
			}
			else
			{
				cColor0 = SRAM[IO_COLPF2];
				cColor1 = (SRAM[IO_COLPF2] & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);
				cPriority0 = PRIO_PF2;
				cPriority1 = PRIO_PF1;
			}
		}

		switch(cPriorMode)
		{
		case 0:
			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;
			break;

		case 1:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cOutputData >> 4) : (cOutputData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = SRAM[IO_COLBK] | (cOutputData >> 4);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			else
			{
				cColor = SRAM[IO_COLBK] | (cOutputData & 0x0f);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			cMask >>= 4;
			break;

		case 2:
			{
				u8 aColorTable[16] =
					{
						SRAM[IO_COLPM0_TRIG2],
						SRAM[IO_COLPM1_TRIG3],
						SRAM[IO_COLPM2_PAL],
						SRAM[IO_COLPM3],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
					};
				if(cMask > 0x08)
				{
					cColor = aColorTable[cOutputData >> 4];
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				}
				else
				{
					cColor = aColorTable[cOutputData & 0x0f];
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pDestination)++ = cColor;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				}
			}
			cMask >>= 4;
			break;

		case 3:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cOutputData >> 4) : (cOutputData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = (cOutputData & 0xf0) ? (SRAM[IO_COLBK] | (cOutputData & 0xf0)) : (SRAM[IO_COLBK] & 0xf0);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			else
			{
				cColor = (cOutputData & 0x0f) ? (SRAM[IO_COLBK] | (cOutputData << 4)) : (SRAM[IO_COLBK] & 0xf0);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			cMask >>= 4;
			break;
		}

		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawVisibleBlankLine(
	_6502_Context_t *pContext,
	u8 *pDestination,
	u8 *pPriorityData)
{
	/* Cycle c covers line-buffer pixels 24 + 4c like active lines and the
	 * P/M clock, so the fill starts at cycle 6 = pixel 48. */
	AtariIo_StepClockActions(pContext, ACTIVE_LINE_COLOR_BURST_CYCLES);
	AtariIo_DrawBackgroundClipped(
		pContext,
		pDestination,
		pPriorityData,
		ACTIVE_LINE_HSYNC_PIXELS + ACTIVE_LINE_COLOR_BURST_CYCLES * 4,
		CYCLES_PER_LINE - ACTIVE_LINE_COLOR_BURST_CYCLES);
}

static void AtariIo_DrawLineMode3(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cInverse;
	u8 cColor;
	u8 cColor0;
	u8 cColor1;
	u8 cPriority0;
	u8 cPriority1;

	u32 lVerticalScrollOffset = pIoData->cModeLineRowCounter & 0x0f;
	u8 cChactl = SRAM[IO_CHACTL];

	/* AHRM 4.7: mode 3 rows 10-15 repeat rows 2-7. */
	if(lVerticalScrollOffset >= 10)
		lVerticalScrollOffset -= 8;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfc00;
		u8 cPriorMode = SRAM[IO_PRIOR] >> 6;
		u8 cOutputData;

		if(cMask == 0x00)
		{
			u8 cRaw = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);
			u8 cBit7 = cRaw & 0x80;
			cCharacter = cRaw & 0x7f;

			if(cCharacter < 0x60)
			{
				if(lVerticalScrollOffset < 8)
				{
					u32 lRow = (cChactl & 0x04) ? (7 - lVerticalScrollOffset) : lVerticalScrollOffset;
					cData = AtariIo_FetchUnbufferedDisplayByte(
						pContext,
						sChbase + cCharacter * 8 + lRow,
						3);
				}
				else
					cData = 0x00;
			}
			else
			{
				if(lVerticalScrollOffset < 2)
				{
					cData = 0x00;
				}
				else if(lVerticalScrollOffset < 8)
				{
					u32 lRow = (cChactl & 0x04) ? (7 - lVerticalScrollOffset) : lVerticalScrollOffset;
					cData = AtariIo_FetchUnbufferedDisplayByte(
						pContext,
						sChbase + cCharacter * 8 + lRow,
						3);
				}
				else
				{
					u32 lDescRow = lVerticalScrollOffset - 8;
					u32 lRow = (cChactl & 0x04) ? (7 - lDescRow) : lDescRow;
					cData = AtariIo_FetchUnbufferedDisplayByte(
						pContext,
						sChbase + cCharacter * 8 + lRow,
						3);
				}
			}

			if(cBit7 && (cChactl & 0x01))
			{
				/* CHACTL bit 0: blank characters with name bit 7 set */
				cData = 0x00;
				cInverse = cChactl & 0x02 ? 0x80 : 0x00;
			}
			else
			{
				/* CHACTL bit 1: invert characters with name bit 7 set */
				cInverse = cBit7 && (cChactl & 0x02) ? 0x80 : 0x00;
			}

			cMask = 0x80;
		}

		cOutputData = cData;
		if(cInverse && cPriorMode != 0)
		{
			cOutputData ^= 0xff;
		}

		if(cPriorMode == 0)
		{
			if(cInverse)
			{
				cColor0 = (SRAM[IO_COLPF2] & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);
				cColor1 = SRAM[IO_COLPF2];
				cPriority0 = PRIO_PF1;
				cPriority1 = PRIO_PF2;
			}
			else
			{
				cColor0 = SRAM[IO_COLPF2];
				cColor1 = (SRAM[IO_COLPF2] & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);
				cPriority0 = PRIO_PF2;
				cPriority1 = PRIO_PF1;
			}
		}

		switch(cPriorMode)
		{
		case 0:
			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;

			if(cOutputData & cMask)
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor1;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority1;
			}
			else
			{
				*(pIoData->tDrawLineData.pDestination)++ = cColor0;
				*(pIoData->tDrawLineData.pPriorityData)++ = cPriority0;
			}
			cMask >>= 1;
			break;

		case 1:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cOutputData >> 4) : (cOutputData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = SRAM[IO_COLBK] | (cOutputData >> 4);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			else
			{
				cColor = SRAM[IO_COLBK] | (cOutputData & 0x0f);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			cMask >>= 4;
			break;

		case 2:
			{
				u8 aColorTable[16] =
					{
						SRAM[IO_COLPM0_TRIG2],
						SRAM[IO_COLPM1_TRIG3],
						SRAM[IO_COLPM2_PAL],
						SRAM[IO_COLPM3],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
					};

				if(cMask > 0x08)
				{
					cColor = aColorTable[cOutputData >> 4];
				}
				else
				{
					cColor = aColorTable[cOutputData & 0x0f];
				}

				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			cMask >>= 4;
			break;

		case 3:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cOutputData >> 4) : (cOutputData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = (cOutputData & 0xf0) ? (SRAM[IO_COLBK] | (cOutputData & 0xf0)) : (SRAM[IO_COLBK] & 0xf0);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			else
			{
				cColor = (cOutputData & 0x0f) ? (SRAM[IO_COLBK] | (cOutputData << 4)) : (SRAM[IO_COLBK] & 0xf0);
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pDestination)++ = cColor;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
				*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			}
			cMask >>= 4;
			break;
		}

		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode4(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cColor;
	u8 cPriority;
	u8 cInverse;

	/* AHRM 4.7: mode 4 rows 8-15 repeat rows 0-7. */
	u32 lVerticalScrollOffset = pIoData->cModeLineRowCounter & 0x07;
	u8 cChactl = SRAM[IO_CHACTL];
	if(cChactl & 0x04)
		lVerticalScrollOffset = 7 - lVerticalScrollOffset;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfc00;

		if(cMask == 0x00)
		{
			cCharacter = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);

			cInverse = cCharacter & 0x80;
			cCharacter &= 0x7f;

			cData = AtariIo_FetchUnbufferedDisplayByte(
				pContext,
				sChbase + cCharacter * 8 + lVerticalScrollOffset,
				3);
			cMask = 0x02;
		}

		if(cInverse)
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF3]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF3};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}
		else
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF2]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF2};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;

		if(cInverse)
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF3]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF3};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}
		else
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF2]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF2};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;
		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode5(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cColor;
	u8 cPriority;
	u8 cInverse;
	u32 lVerticalScrollLine = pIoData->cModeLineRowCounter & 0x0f;
	u8 cChactl = SRAM[IO_CHACTL];

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	u32 lVerticalScrollOffset = lVerticalScrollLine >> 1;
	if(cChactl & 0x04)
		lVerticalScrollOffset = 7 - lVerticalScrollOffset;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfc00;

		if(cMask == 0x00)
		{
			cCharacter = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);

			cInverse = cCharacter & 0x80;
			cCharacter &= 0x7f;

			cData = AtariIo_FetchUnbufferedDisplayByte(
				pContext,
				sChbase + cCharacter * 8 + lVerticalScrollOffset,
				3);
			cMask = 0x02;
		}

		if(cInverse)
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF3]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF3};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}
		else
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF2]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF2};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;

		if(cInverse)
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF3]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF3};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}
		else
		{
			u8 aColorTable[4] = {SRAM[IO_COLBK], SRAM[IO_COLPF0], SRAM[IO_COLPF1], SRAM[IO_COLPF2]};
			u8 aPriorityTable[4] = {PRIO_BKG, PRIO_PF0, PRIO_PF1, PRIO_PF2};
			cColor = aColorTable[(cData >> 6) & 0x3];
			cPriority = aPriorityTable[(cData >> 6) & 0x3];
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;
		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode6(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cColorIndex;
	u8 cPriority;

	/* AHRM 4.7: mode 6 rows 8-15 repeat rows 0-7. */
	u32 lVerticalScrollOffset = pIoData->cModeLineRowCounter & 0x07;
	u8 cChactl = SRAM[IO_CHACTL];
	if(cChactl & 0x04)
		lVerticalScrollOffset = 7 - lVerticalScrollOffset;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 4;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfe00;

		if(cMask == 0x00)
		{
			cCharacter = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);

			cColorIndex = cCharacter >> 6;
			cPriority = PRIO_PF0 << cColorIndex;
			cCharacter &= 0x3f;

			cData = AtariIo_FetchUnbufferedDisplayByte(
				pContext,
				sChbase + cCharacter * 8 + lVerticalScrollOffset,
				3);
			cMask = 0x08;
		}

		u8 cColor0 = SRAM[IO_COLBK];
		u8 cColor1 = cColorIndex == 0 ? SRAM[IO_COLPF0] :
					 cColorIndex == 1 ? SRAM[IO_COLPF1] :
					 cColorIndex == 2 ? SRAM[IO_COLPF2] :
										SRAM[IO_COLPF3];

		if(cData & 0x80)
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;

			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		}
		else
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
		}

		cData <<= 1;

		if(cData & 0x80)
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;

			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		}
		else
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
		}

		cData <<= 1;
		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode7(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cCharacter;
	u8 cData;
	u8 cColorIndex;
	u8 cPriority;
	u32 lVerticalScrollLine = pIoData->cModeLineRowCounter & 0x0f;
	u8 cChactl = SRAM[IO_CHACTL];

	u32 lVerticalScrollOffset = lVerticalScrollLine >> 1;
	if(cChactl & 0x04)
		lVerticalScrollOffset = 7 - lVerticalScrollOffset;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 4;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u16 sChbase = ((u16)AtariIo_CurrentChbaseRegister(pContext) << 8) & 0xfe00;

		if(cMask == 0x00)
		{
			cCharacter = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, 0);

			cColorIndex = cCharacter >> 6;
			cPriority = PRIO_PF0 << cColorIndex;
			cCharacter &= 0x3f;

			cData = AtariIo_FetchUnbufferedDisplayByte(
				pContext,
				sChbase + cCharacter * 8 + lVerticalScrollOffset,
				3);
			cMask = 0x08;
		}

		u8 cColor0 = SRAM[IO_COLBK];
		u8 cColor1 = cColorIndex == 0 ? SRAM[IO_COLPF0] :
					 cColorIndex == 1 ? SRAM[IO_COLPF1] :
					 cColorIndex == 2 ? SRAM[IO_COLPF2] :
										SRAM[IO_COLPF3];

		if(cData & 0x80)
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;

			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		}
		else
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
		}

		cData <<= 1;

		if(cData & 0x80)
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;
			*(pIoData->tDrawLineData.pDestination)++ = cColor1;

			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
			*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		}
		else
		{
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;
			*(pIoData->tDrawLineData.pDestination)++ = cColor0;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
		}

		cData <<= 1;
		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode8(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData = 0x00;
	u8 cIndex;
	u8 cColor;
	u8 cPriority;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 8;
	u32 lCycle;
	u8 cPhase = 0x08;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		if(cPhase == 0x08)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cPhase = 0x00;
		}

		cIndex = (cData >> (6 - ((cPhase >> 1) * 2))) & 0x03;
		cColor = cIndex == 0 ? SRAM[IO_COLBK] :
				 cIndex == 1 ? SRAM[IO_COLPF0] :
				 cIndex == 2 ? SRAM[IO_COLPF1] :
							  SRAM[IO_COLPF2];
		cPriority = cIndex == 0 ? PRIO_BKG :
					 cIndex == 1 ? PRIO_PF0 :
					 cIndex == 2 ? PRIO_PF1 :
								  PRIO_PF2;

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cPhase++;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineMode9(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData = 0x00;
	u8 cColor;
	u8 cPriority;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 8;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		if(cMask == 0x00)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cMask = 0x80;
		}

		if(cData & cMask)
		{
			cColor = SRAM[IO_COLPF0];
			cPriority = PRIO_PF0;
		}
		else
		{
			cColor = SRAM[IO_COLBK];
			cPriority = PRIO_BKG;
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineModeA(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData = 0x00;
	u8 cIndex;
	u8 cColor;
	u8 cPriority;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 4;
	u32 lCycle;
	u8 cPhase = 0x04;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		if(cPhase == 0x04)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cPhase = 0x00;
		}

		cIndex = (cData >> (6 - (cPhase * 2))) & 0x03;
		cColor = cIndex == 0 ? SRAM[IO_COLBK] :
				 cIndex == 1 ? SRAM[IO_COLPF0] :
				 cIndex == 2 ? SRAM[IO_COLPF1] :
							  SRAM[IO_COLPF2];
		cPriority = cIndex == 0 ? PRIO_BKG :
					 cIndex == 1 ? PRIO_PF0 :
					 cIndex == 2 ? PRIO_PF1 :
								  PRIO_PF2;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cPhase++;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineModeB(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData = 0x00;
	u8 cColor;
	u8 cPriority;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 4;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		if(cMask == 0x00)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cMask = 0x80;
		}

		if(cData & cMask)
		{
			cColor = SRAM[IO_COLPF0];
			cPriority = PRIO_PF0;
		}
		else
		{
			cColor = SRAM[IO_COLBK];
			cPriority = PRIO_BKG;
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cMask >>= 1;

		if(cData & cMask)
		{
			cColor = SRAM[IO_COLPF0];
			cPriority = PRIO_PF0;
		}
		else
		{
			cColor = SRAM[IO_COLBK];
			cPriority = PRIO_BKG;
		}

		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cMask >>= 1;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineModeC(_6502_Context_t *pContext)
{
	AtariIo_DrawLineModeB(pContext);
}

static void AtariIo_DrawLineModeD(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData = 0x00;
	u8 cColor;
	u8 cPriority;

	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cPhase = 0x02;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		if(cPhase == 0x02)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cPhase = 0x00;
		}

		cColor = ((cData >> 6) & 0x03) == 0 ? SRAM[IO_COLBK] :
				 ((cData >> 6) & 0x03) == 1 ? SRAM[IO_COLPF0] :
				 ((cData >> 6) & 0x03) == 2 ? SRAM[IO_COLPF1] :
											  SRAM[IO_COLPF2];
		cPriority = ((cData >> 6) & 0x03) == 0 ? PRIO_BKG :
					 ((cData >> 6) & 0x03) == 1 ? PRIO_PF0 :
					 ((cData >> 6) & 0x03) == 2 ? PRIO_PF1 :
												  PRIO_PF2;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;

		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;

		cColor = ((cData >> 6) & 0x03) == 0 ? SRAM[IO_COLBK] :
				 ((cData >> 6) & 0x03) == 1 ? SRAM[IO_COLPF0] :
				 ((cData >> 6) & 0x03) == 2 ? SRAM[IO_COLPF1] :
											  SRAM[IO_COLPF2];
		cPriority = ((cData >> 6) & 0x03) == 0 ? PRIO_BKG :
					 ((cData >> 6) & 0x03) == 1 ? PRIO_PF0 :
					 ((cData >> 6) & 0x03) == 2 ? PRIO_PF1 :
												  PRIO_PF2;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pDestination)++ = cColor;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;
		*(pIoData->tDrawLineData.pPriorityData)++ = cPriority;

		cData <<= 2;
		cPhase++;
		AtariIo_DrawClockAction(pContext);
	}
}

static void AtariIo_DrawLineModeE(_6502_Context_t *pContext)
{
	AtariIo_DrawLineModeD(pContext);
}

static void AtariIo_DrawLineModeF(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData;
	u8 cColor;
	u32 lPlayfieldCycles = pIoData->tDrawLineData.lBytesPerLine * 2;
	u32 lCycle;
	u8 cMask = 0x00;
	u8 cBufferIndex = 0x00;

	for(lCycle = 0; lCycle < lPlayfieldCycles; lCycle++)
	{
		u8 cPriorMode = SRAM[IO_PRIOR] >> 6;

		if(cMask == 0x00)
		{
			cData = AtariIo_FetchBufferedDisplayByte(pContext, cBufferIndex++, BITMAP_DMA_OFFSET);
			cMask = 0x80;
		}

		switch(cPriorMode)
		{
		case 0:
			{
				u8 cColor0 = SRAM[IO_COLPF2];
				u8 cColor1 = (SRAM[IO_COLPF2] & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);

				if(cData & cMask)
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor1;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF1;
				}
				else
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor0;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF2;
				}

				cMask >>= 1;

				if(cData & cMask)
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor1;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF1;
				}
				else
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor0;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF2;
				}

				cMask >>= 1;

				if(cData & cMask)
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor1;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF1;
				}
				else
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor0;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF2;
				}

				cMask >>= 1;

				if(cData & cMask)
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor1;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF1;
				}
				else
				{
					*(pIoData->tDrawLineData.pDestination)++ = cColor0;
					*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_PF2;
				}

				cMask >>= 1;
			}
			break;

		case 1:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cData >> 4) : (cData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = SRAM[IO_COLBK] | (cData >> 4);
			}
			else
			{
				cColor = SRAM[IO_COLBK] | (cData & 0x0f);
			}

			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;

			cMask >>= 4;
			break;

		case 2:
			{
				u8 aColorTable[16] =
					{
						SRAM[IO_COLPM0_TRIG2],
						SRAM[IO_COLPM1_TRIG3],
						SRAM[IO_COLPM2_PAL],
						SRAM[IO_COLPM3],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLBK],
						SRAM[IO_COLPF0],
						SRAM[IO_COLPF1],
						SRAM[IO_COLPF2],
						SRAM[IO_COLPF3],
					};

				if(cMask > 0x08)
				{
					cColor = aColorTable[cData >> 4];
				}
				else
				{
					cColor = aColorTable[cData & 0x0f];
				}
			}

			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;

			cMask >>= 4;
			break;

		case 3:
			AtariIo_RecordGtiaPixel(pIoData, (cMask > 0x08) ? (cData >> 4) : (cData & 0x0f));
			if(cMask > 0x08)
			{
				cColor = (cData & 0xf0) ? (SRAM[IO_COLBK] | (cData & 0xf0)) : (SRAM[IO_COLBK] & 0xf0);
			}
			else
			{
				cColor = (cData & 0x0f) ? (SRAM[IO_COLBK] | (cData << 4)) : (SRAM[IO_COLBK] & 0xf0);
			}

			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;
			*(pIoData->tDrawLineData.pDestination)++ = cColor;

			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;
			*(pIoData->tDrawLineData.pPriorityData)++ = PRIO_BKG;

			cMask >>= 4;
			break;
		}

		AtariIo_DrawClockAction(pContext);
	}
}

void AtariIoFetchLine(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	if(pIoData->tVideoData.lCurrentDisplayLine == LAST_VISIBLE_LINE + 1)
	{
		pIoData->lNextDisplayListLine = 8;
	}

	// Playfield DMA active?
	if((SRAM[IO_DMACTL] & 0x20)) // && (SRAM[IO_DMACTL] & 0x03))
	{
		// Do we need to fetch a new display list command?
		if(pIoData->tVideoData.lCurrentDisplayLine == pIoData->lNextDisplayListLine)
		{
			u8 cOldDisplayListCommand = pIoData->cCurrentDisplayListCommand;
			pIoData->tDrawLineData.cDisplayListInstructionDmaPending = 1;
#ifdef VERBOSE_DL
			if(pIoData->tVideoData.lCurrentDisplayLine == 8)
			{
				printf("DL START\n");
			}

			printf("             [%16llu]", pContext->llCycleCounter);
			printf(" DL: %3lu", pIoData->tVideoData.lCurrentDisplayLine);
			printf(" $%04X:", pIoData->sDisplayListAddress);
#endif
			// Fetch new display list command
			pIoData->cCurrentDisplayListCommand = AtariIo_AnticRead(pContext, pIoData->sDisplayListAddress);
			FIXED_ADD(pIoData->sDisplayListAddress, 0x03ff, 1);

			// LMS (bit 6 on modes 2-F) or JUMP (instruction 01) schedule 2
			// more DMA steals for the address on cycles 6 and 7 (AHRM 4.6,
			// 4.14).  On blank lines bit 6 is part of the line count.
			if(((pIoData->cCurrentDisplayListCommand & 0x0f) >= 0x02 &&
				(pIoData->cCurrentDisplayListCommand & 0x40)) ||
			   (pIoData->cCurrentDisplayListCommand & 0x0f) == 0x01)
			{
				pIoData->tDrawLineData.cDisplayListAddressDmaRemaining = 2;
			}

			// Mode-line row counter setup (AHRM 4.7).  The 4-bit delta
			// counter starts at 0, or at VSCROL when this mode line enters
			// a vertically scrolled region.  It normally runs to the static
			// end row; the first line after a scrolled region instead ends
			// when the counter matches the live VSCROL value.
			{
				u8 cStartRow = 0;
				u8 cEndRow;
				u8 bScrollExit = 0;
				u32 lModeLineRows;

				if((pIoData->cCurrentDisplayListCommand & 0x0f) == 0x00)
				{
					cEndRow = (pIoData->cCurrentDisplayListCommand & 0x70) >> 4;
				}
				else if((pIoData->cCurrentDisplayListCommand & 0x0f) == 0x01)
				{
					/* A jump is one blank line; bits 4-6 are not a count
					 * (AHRM 4.6).  It only grows when it ends a scrolled
					 * region. */
					cEndRow = 0;
				}
				else
				{
					cEndRow = (u8)((m_aAnticModeInfoTable[pIoData->cCurrentDisplayListCommand & 0x0f].lNumberOfLines - 1) & 0x0f);
				}

				if(((cOldDisplayListCommand & 0x2f) < 0x22) &&
				   ((pIoData->cCurrentDisplayListCommand & 0x2f) >= 0x22))
				{
					/* Region entry: the counter starts at VSCROL (deadline
					 * cycle 0).  Values above the natural end row wrap the
					 * 4-bit counter and extend the mode line (GTIA 9++). */
					cStartRow = SRAM[IO_VSCROL] & 0x0f;
				}
				else if(((cOldDisplayListCommand & 0x2f) >= 0x22) &&
						((pIoData->cCurrentDisplayListCommand & 0x2f) < 0x22))
				{
					/* Region exit: this line ends when the counter matches
					 * the live VSCROL value instead of the static end row. */
					bScrollExit = 1;
				}

				pIoData->cModeLineRowCounter = cStartRow;
				pIoData->cModeLineEndRow = cEndRow;
				pIoData->bModeLineScrollExit = bScrollExit;
				pIoData->bModeLineExitDli =
					bScrollExit &&
					(pIoData->cCurrentDisplayListCommand & 0x80) &&
					(pIoData->cCurrentDisplayListCommand & 0x4f) != 0x41;
				pIoData->bModeLineEndsThisLine = 0;

				if(bScrollExit)
				{
					lModeLineRows = (u32)(((SRAM[IO_VSCROL] - cStartRow) & 0x0f) + 1);
				}
				else
				{
					lModeLineRows = (u32)(((cEndRow - cStartRow) & 0x0f) + 1);
				}

				pIoData->lNextDisplayListLine =
					pIoData->tVideoData.lCurrentDisplayLine + lModeLineRows;
			}

			// DLI?  Exit lines are armed dynamically at cycle 6 of the
			// scanline whose row counter matches VSCROL (AHRM 4.8: VSCROL
			// writes affect the DLI only through cycle 5).
			if(pIoData->cCurrentDisplayListCommand & 0x80)
			{
				if((pIoData->cCurrentDisplayListCommand & 0x4f) == 0x41)
				{
					/* JVB mode line height is one scanline while replayed. */
					pIoData->llDliCycle = pIoData->llCycle + DLI_HORIZONTAL_OFFSET;
					AtariIoCycleTimedEventUpdate(pContext);
				}
				else if(!pIoData->bModeLineScrollExit)
				{
					pIoData->llDliCycle =
						pIoData->llCycle +
						(pIoData->lNextDisplayListLine - pIoData->tVideoData.lCurrentDisplayLine - 1) * CYCLES_PER_LINE +
						DLI_HORIZONTAL_OFFSET;
					AtariIoCycleTimedEventUpdate(pContext);
				}
			}

			// Fetch new display list address.  The address bytes wrap within
			// the 1K block (AHRM 4.6).
			if((pIoData->cCurrentDisplayListCommand & 0x0f) == 0x01)
			{
				u16 sHighAddress = pIoData->sDisplayListAddress;

				FIXED_ADD(sHighAddress, 0x03ff, 1);
				pIoData->sDisplayListAddress =
					AtariIo_AnticRead(pContext, pIoData->sDisplayListAddress) |
					(AtariIo_AnticRead(pContext, sHighAddress) << 8);
			}

			// Wait for VBL?
			if((pIoData->cCurrentDisplayListCommand & 0x4f) == 0x41)
			{
				pIoData->lNextDisplayListLine = 8;
			}

			// Fetch new display memory address
			if((pIoData->cCurrentDisplayListCommand & 0x4f) >= 0x42)
			{
				pIoData->sDisplayMemoryAddress = AtariIo_AnticRead(pContext, pIoData->sDisplayListAddress);
				FIXED_ADD(pIoData->sDisplayListAddress, 0x03ff, 1);
				pIoData->sDisplayMemoryAddress |= AtariIo_AnticRead(pContext, pIoData->sDisplayListAddress) << 8;
				FIXED_ADD(pIoData->sDisplayListAddress, 0x03ff, 1);
			}

			if((pIoData->cCurrentDisplayListCommand & 0x0f) > 0x01)
			{
				pIoData->sRowDisplayMemoryAddress = pIoData->sDisplayMemoryAddress;
				pIoData->bFirstRowScanline = 1;
			}

#ifdef VERBOSE_DL
			printf("%02X", pIoData->cCurrentDisplayListCommand);

			if((pIoData->cCurrentDisplayListCommand & 0x8f) > 0x81)
			{
				printf(" DLI");
			}

			if((pIoData->cCurrentDisplayListCommand & 0x4f) > 0x41)
			{
				printf(" MEM(%04X)", pIoData->sDisplayMemoryAddress);
			}

			if((pIoData->cCurrentDisplayListCommand & 0x2f) > 0x21)
			{
				printf(" VSCR");
			}

			if((pIoData->cCurrentDisplayListCommand & 0x1f) > 0x11)
			{
				printf(" HSCR");
			}

			if((pIoData->cCurrentDisplayListCommand & 0x4f) == 0x01)
			{
				printf(" JMP(%04X)", pIoData->sDisplayListAddress);
			}

			if((pIoData->cCurrentDisplayListCommand & 0x4f) == 0x41)
			{
				printf(" JMPVBL(%04X)", pIoData->sDisplayListAddress);
			}

			printf("\n");
#endif
		}
	}
}

void AtariIoDrawLine(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 *pLineDestination =
		(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
		pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;
	u8 *pLinePriorityData =
		pIoData->tVideoData.pPriorityData +
		pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

	u64 llLineStartCycle = pIoData->llDisplayListFetchCycle;
	if(pIoData->llCycle < llLineStartCycle) pIoData->llCycle = llLineStartCycle;

	if(pIoData->tVideoData.lCurrentDisplayLine < FIRST_VISIBLE_LINE ||
	   pIoData->tVideoData.lCurrentDisplayLine > LAST_VISIBLE_LINE)
	{
		u32 i;
		for(i = 0; i < 114; i++)
		{
			AtariIo_DrawClockAction(pContext);
		}
		return;
	}

	if((SRAM[IO_DMACTL] & 0x20) && (SRAM[IO_DMACTL] & 0x03))
	{
		if((pIoData->cCurrentDisplayListCommand & 0x0f) < 2)
		{
			AtariIo_DrawVisibleBlankLine(pContext, pLineDestination, pLinePriorityData);
		}
		else
		{
			ActiveLineGeometry_t tGeometry;
			ActiveLineGeometry_t tVisibleGeometry;
			u8 bClipScrolledNonWide = 0;
			u8 cMode = pIoData->cCurrentDisplayListCommand & 0x0f;
			u32 lLineBaseOffset =
				pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;
			u8 cBaseColor;
			u32 i;

			if(!AtariIo_ComputeActiveLineGeometry(
				pIoData->cCurrentDisplayListCommand,
				SRAM[IO_DMACTL] & 0x03,
				SRAM[IO_HSCROL] & 0x0f,
				m_aAnticModeInfoTable[cMode].lPixelsPerByte,
				&tGeometry))
			{
				AtariIo_DrawVisibleBlankLine(pContext, pLineDestination, pLinePriorityData);
				return;
			}

			if((pIoData->cCurrentDisplayListCommand & 0x10) &&
			   ((SRAM[IO_DMACTL] & 0x03) != 0x03))
			{
				if(AtariIo_ComputeActiveLineGeometry(
					   pIoData->cCurrentDisplayListCommand & 0xef,
					   SRAM[IO_DMACTL] & 0x03,
					   0,
					   m_aAnticModeInfoTable[cMode].lPixelsPerByte,
					   &tVisibleGeometry))
				{
					bClipScrolledNonWide = 1;
				}
			}

			cBaseColor = AtariIo_GetCurrentBackgroundColor(pContext);
			for(i = 0; i < PIXELS_PER_LINE; i++)
			{
				pLineDestination[i] = cBaseColor;
				pLinePriorityData[i] = PRIO_BKG;
			}

			pIoData->tDrawLineData.pDestination =
				(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
				lLineBaseOffset +
				tGeometry.lPlayfieldStartX;

			pIoData->tDrawLineData.pPriorityData =
				pIoData->tVideoData.pPriorityData +
				lLineBaseOffset +
				tGeometry.lPlayfieldStartX;
			pIoData->tDrawLineData.lBytesPerLine = tGeometry.lBytesPerLine;

			AtariIo_StepClockActions(pContext, ACTIVE_LINE_COLOR_BURST_CYCLES);
			AtariIo_DrawBackgroundClipped(
				pContext,
				pLineDestination,
				pLinePriorityData,
				tGeometry.lLeftBorderStartX,
				tGeometry.lLeftBorderCycles);

			pIoData->tDrawLineData.sDisplayMemoryAddress = pIoData->sRowDisplayMemoryAddress;

			m_aAnticModeInfoTable[cMode].DrawFunction(pContext);

			if(bClipScrolledNonWide)
			{
				u32 lFetchStartX = tGeometry.lPlayfieldStartX;
				u32 lFetchEndX = lFetchStartX + tGeometry.lPlayfieldPixelWidth;
				u32 lVisibleStartX = tVisibleGeometry.lPlayfieldStartX;
				u32 lVisibleEndX =
					lVisibleStartX + tVisibleGeometry.lPlayfieldPixelWidth;
				u32 lLeftClipEnd = MIN(lFetchEndX, lVisibleStartX);
				u32 lRightClipStart = MAX(lFetchStartX, lVisibleEndX);

				AtariIo_FillBackgroundSpan(
					pLineDestination,
					pLinePriorityData,
					lFetchStartX,
					lLeftClipEnd,
					cBaseColor,
					1);
				AtariIo_FillBackgroundSpan(
					pLineDestination,
					pLinePriorityData,
					lRightClipStart,
					lFetchEndX,
					cBaseColor,
					1);
			}

			if(pIoData->bFirstRowScanline)
			{
				AtariIoAdvanceDisplayMemoryRow(pIoData);
				pIoData->bFirstRowScanline = 0;
			}

			if(pIoData->llCycle < llLineStartCycle + 114)
			{
				AtariIo_DrawBackgroundClipped(
					pContext,
					pLineDestination,
					pLinePriorityData,
					tGeometry.lPlayfieldStartX + tGeometry.lPlayfieldPixelWidth,
					(u32)((llLineStartCycle + 114) - pIoData->llCycle));
			}
		}
	}
	else
	{
		AtariIo_DrawVisibleBlankLine(pContext, pLineDestination, pLinePriorityData);
	}
}

#define DRAW_PLAYER_PIXEL(offset)                                                   \
	if(cOverlap && (pPriorityData[offset] & cOverlap))                              \
	{                                                                               \
		if(cSpecial && (pPriorityData[offset] & PRIO_PF1))                          \
			pDestination[offset] |= cColor & 0xf0;                                  \
		else if(!(pPriorityData[offset] & cPriorityMask))                           \
			pDestination[offset] |= cColor;                                         \
	}                                                                               \
	else                                                                            \
	{                                                                               \
		if(cSpecial && (pPriorityData[offset] & PRIO_PF1))                          \
			pDestination[offset] = (pDestination[offset] & 0x0f) | (cColor & 0xf0); \
		else if(!(pPriorityData[offset] & cPriorityMask))                           \
			pDestination[offset] = cColor;                                          \
	};

static u8 AtariIo_DrawPlayer(
	u8 cColor,
	u8 cSize,
	u8 cData,
	u8 cPriorityMask,
	u8 cPriority,
	u8 *pPriorityData,
	u8 *pDestination,
	u8 cSpecial,
	u8 cOverlap)
{
	u8 cMask = 0x80;
	u8 cCollision = 0;

	if((cSize & 0x3) == 0x1)
	{
		while(cMask)
		{
			if(cData & cMask)
			{
				DRAW_PLAYER_PIXEL(0);
				DRAW_PLAYER_PIXEL(1);
				DRAW_PLAYER_PIXEL(2);
				DRAW_PLAYER_PIXEL(3);

				pPriorityData[0] |= cPriority;
				pPriorityData[1] |= cPriority;
				pPriorityData[2] |= cPriority;
				pPriorityData[3] |= cPriority;

				cCollision |= pPriorityData[0];
				cCollision |= pPriorityData[1];
				cCollision |= pPriorityData[2];
				cCollision |= pPriorityData[3];
			}

			pPriorityData += 4;
			pDestination += 4;
			cMask >>= 1;
		}
	}
	else if((cSize & 0x3) == 0x3)
	{
		while(cMask)
		{
			if(cData & cMask)
			{
				DRAW_PLAYER_PIXEL(0);
				DRAW_PLAYER_PIXEL(1);
				DRAW_PLAYER_PIXEL(2);
				DRAW_PLAYER_PIXEL(3);
				DRAW_PLAYER_PIXEL(4);
				DRAW_PLAYER_PIXEL(5);
				DRAW_PLAYER_PIXEL(6);
				DRAW_PLAYER_PIXEL(7);

				pPriorityData[0] |= cPriority;
				pPriorityData[1] |= cPriority;
				pPriorityData[2] |= cPriority;
				pPriorityData[3] |= cPriority;
				pPriorityData[4] |= cPriority;
				pPriorityData[5] |= cPriority;
				pPriorityData[6] |= cPriority;
				pPriorityData[7] |= cPriority;

				cCollision |= pPriorityData[0];
				cCollision |= pPriorityData[1];
				cCollision |= pPriorityData[2];
				cCollision |= pPriorityData[3];
				cCollision |= pPriorityData[4];
				cCollision |= pPriorityData[5];
				cCollision |= pPriorityData[6];
				cCollision |= pPriorityData[7];
			}

			pPriorityData += 8;
			pDestination += 8;
			cMask >>= 1;
		}
	}
	else
	{
		while(cMask)
		{
			if(cData & cMask)
			{
				DRAW_PLAYER_PIXEL(0);
				DRAW_PLAYER_PIXEL(1);

				pPriorityData[0] |= cPriority;
				pPriorityData[1] |= cPriority;

				cCollision |= pPriorityData[0];
				cCollision |= pPriorityData[1];
			}

			pPriorityData += 2;
			pDestination += 2;
			cMask >>= 1;
		}
	}

	if(cSpecial)
	{
		cCollision = (cCollision & ~(PRIO_PF1 | PRIO_PF2)) | (cCollision & PRIO_PF1 ? PRIO_PF2 : 0);
	}

	return cCollision;
}

#define DRAW_MISSILE_PIXEL(offset)                                              \
	if(cSpecial && (pPriorityData[offset] & PRIO_PF1))                          \
		pDestination[offset] = (pDestination[offset] & 0x0f) | (cColor & 0xf0); \
	else if(!(pPriorityData[offset] & cPriorityMask))                           \
		pDestination[offset] = cColor;

static u8 AtariIo_DrawMissile(
	u8 cNumber,
	u8 cColor,
	u8 cSize,
	u8 cData,
	u8 cPriorityMask,
	u8 *pPriorityData,
	u8 *pDestination,
	u8 cSpecial)
{
	u8 cCollision = 0;
	u8 cMask;

	cNumber <<= 1;
	cMask = 0x02 << cNumber;

	if((cSize & (0x03 << cNumber)) == (0x01 << cNumber))
	{
		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(0);
			DRAW_MISSILE_PIXEL(1);
			DRAW_MISSILE_PIXEL(2);
			DRAW_MISSILE_PIXEL(3);

			cCollision |= pPriorityData[0];
			cCollision |= pPriorityData[1];
			cCollision |= pPriorityData[2];
			cCollision |= pPriorityData[3];
		}

		cMask >>= 1;

		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(4);
			DRAW_MISSILE_PIXEL(5);
			DRAW_MISSILE_PIXEL(6);
			DRAW_MISSILE_PIXEL(7);

			cCollision |= pPriorityData[4];
			cCollision |= pPriorityData[5];
			cCollision |= pPriorityData[6];
			cCollision |= pPriorityData[7];
		}
	}
	else if((cSize & (0x03 << cNumber)) == (0x03 << cNumber))
	{
		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(0);
			DRAW_MISSILE_PIXEL(1);
			DRAW_MISSILE_PIXEL(2);
			DRAW_MISSILE_PIXEL(3);
			DRAW_MISSILE_PIXEL(4);
			DRAW_MISSILE_PIXEL(5);
			DRAW_MISSILE_PIXEL(6);
			DRAW_MISSILE_PIXEL(7);

			cCollision |= pPriorityData[0];
			cCollision |= pPriorityData[1];
			cCollision |= pPriorityData[2];
			cCollision |= pPriorityData[3];
			cCollision |= pPriorityData[4];
			cCollision |= pPriorityData[5];
			cCollision |= pPriorityData[6];
			cCollision |= pPriorityData[7];
		}

		cMask >>= 1;

		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(8);
			DRAW_MISSILE_PIXEL(9);
			DRAW_MISSILE_PIXEL(10);
			DRAW_MISSILE_PIXEL(11);
			DRAW_MISSILE_PIXEL(12);
			DRAW_MISSILE_PIXEL(13);
			DRAW_MISSILE_PIXEL(14);
			DRAW_MISSILE_PIXEL(15);

			cCollision |= pPriorityData[8];
			cCollision |= pPriorityData[9];
			cCollision |= pPriorityData[10];
			cCollision |= pPriorityData[11];
			cCollision |= pPriorityData[12];
			cCollision |= pPriorityData[13];
			cCollision |= pPriorityData[14];
			cCollision |= pPriorityData[15];
		}
	}
	else
	{
		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(0);
			DRAW_MISSILE_PIXEL(1);

			cCollision |= pPriorityData[0];
			cCollision |= pPriorityData[1];
		}

		cMask >>= 1;

		if(cData & cMask)
		{
			DRAW_MISSILE_PIXEL(2);
			DRAW_MISSILE_PIXEL(3);

			cCollision |= pPriorityData[2];
			cCollision |= pPriorityData[3];
		}
	}

	if(cSpecial)
	{
		cCollision = (cCollision & ~(PRIO_PF1 | PRIO_PF2)) | (cCollision & PRIO_PF1 ? PRIO_PF2 : 0);
	}

	return cCollision;
}

static u32 AtariIo_PlayerStep(u8 cSize)
{
	if((cSize & 0x03) == 0x01)
	{
		return 4;
	}

	if((cSize & 0x03) == 0x03)
	{
		return 8;
	}

	return 2;
}

static u32 AtariIo_MissileWidth(u8 cNumber, u8 cSize)
{
	u8 cShift = (cNumber & 0x03) << 1;

	if((cSize & (0x03 << cShift)) == (0x01 << cShift))
	{
		return 4;
	}

	if((cSize & (0x03 << cShift)) == (0x03 << cShift))
	{
		return 8;
	}

	return 2;
}

static u8 AtariIo_MissileSizeCode(u8 cNumber, u8 cSize)
{
	return (cSize >> ((cNumber & 0x03) << 1)) & 0x03;
}

static void AtariIo_ReloadPlayerShift(u8 *pcShift, u8 *pcState, u8 cData)
{
	*pcShift |= cData;
	*pcState = 0;
}

static void AtariIo_ReloadMissileShift(u8 *pcShift, u8 *pcState, u8 cData)
{
	*pcShift = (*pcShift | cData) & 0x03;
	*pcState = 0;
}

static void AtariIo_AdvancePlayerShift(u8 *pcShift, u8 *pcState, u8 cSize)
{
	*pcState = (u8)((*pcState + 1) & (cSize & 0x03));
	if(*pcState == 0)
	{
		*pcShift <<= 1;
	}
}

static void AtariIo_AdvanceMissileShift(u8 *pcShift, u8 *pcState, u8 cNumber, u8 cSize)
{
	*pcState = (u8)((*pcState + 1) & AtariIo_MissileSizeCode(cNumber, cSize));
	if(*pcState == 0)
	{
		*pcShift = (u8)((*pcShift << 1) & 0x03);
	}
}

/* In hires modes only the 1-bits collide, and they collide as PF2 (AHRM 6.8). */
static u8 AtariIo_HiresCollision(u8 cCollision, u8 cSpecial)
{
	if(cSpecial)
	{
		cCollision = (cCollision & ~(PRIO_PF1 | PRIO_PF2)) | (cCollision & PRIO_PF1 ? PRIO_PF2 : 0);
	}

	return cCollision;
}

/* Collisions use the raw object and playfield signals, independent of color
   and priority (AHRM 6.6). A player also marks the priority buffer, so the
   objects handled after it in the same color clock see it. */
static u8 AtariIo_PlayerClockCollision(u8 cPriority, u8 *pLinePriorityData, u32 lStartX, u8 cSpecial)
{
	u8 cCollision = 0;
	u32 lPixel;

	for(lPixel = lStartX; lPixel < lStartX + 2; lPixel++)
	{
		pLinePriorityData[lPixel] |= cPriority;
		cCollision |= pLinePriorityData[lPixel];
	}

	return AtariIo_HiresCollision(cCollision, cSpecial);
}

static u8 AtariIo_MissileClockCollision(u8 *pLinePriorityData, u32 lStartX, u8 cSpecial)
{
	return AtariIo_HiresCollision(pLinePriorityData[lStartX] | pLinePriorityData[lStartX + 1], cSpecial);
}

#define PRIORITY_SELECT_BAK 0x100

/* GTIA priority logic (AHRM 6.7). cPlayers holds P0-P3 in bits 0-3 and
   cPlayfields PF0-PF3 in bits 0-3. Returns the enabled layers: SF0-SF3 in
   bits 0-3, SP0-SP3 in bits 4-7 and the background SB in bit 8. With
   PRIOR[3:0] = 0 players and playfields mix; conflicting priority bits can
   turn every layer off (black). */
static u16 AtariIo_PrioritySelect(u8 cPrior, u8 cPlayers, u8 cPlayfields)
{
	int bPri0 = (cPrior & 0x01) != 0;
	int bPri1 = (cPrior & 0x02) != 0;
	int bPri2 = (cPrior & 0x04) != 0;
	int bPri3 = (cPrior & 0x08) != 0;
	int bMulti = (cPrior & 0x20) != 0;
	int bPri01 = bPri0 || bPri1;
	int bPri12 = bPri1 || bPri2;
	int bPri23 = bPri2 || bPri3;
	int bPri03 = bPri0 || bPri3;
	int bP0 = (cPlayers & 0x01) != 0;
	int bP1 = (cPlayers & 0x02) != 0;
	int bP2 = (cPlayers & 0x04) != 0;
	int bP3 = (cPlayers & 0x08) != 0;
	int bP01 = bP0 || bP1;
	int bP23 = bP2 || bP3;
	int bPf0 = (cPlayfields & 0x01) != 0;
	int bPf1 = (cPlayfields & 0x02) != 0;
	int bPf2 = (cPlayfields & 0x04) != 0;
	int bPf3 = (cPlayfields & 0x08) != 0;
	int bPf01 = bPf0 || bPf1;
	int bPf23 = bPf2 || bPf3;
	int bSp01 = !(bPf01 && bPri23) && !(bPri2 && bPf23);
	int bSp23 = !bP01 && !(bPf23 && bPri12) && !(bPf01 && !bPri0);
	int bSf3 = bPf3 && !(bP23 && bPri03) && !(bP01 && !bPri2);
	int bSf01 = !(bP23 && bPri0) && !(bP01 && bPri01) && !bSf3;
	u16 sSelect = 0;

	if(bP0 && bSp01)
		sSelect |= 0x10;
	if(bP1 && bSp01 && (!bP0 || bMulti))
		sSelect |= 0x20;
	if(bP2 && bSp23)
		sSelect |= 0x40;
	if(bP3 && bSp23 && (!bP2 || bMulti))
		sSelect |= 0x80;
	if(bPf0 && bSf01)
		sSelect |= 0x01;
	if(bPf1 && bSf01)
		sSelect |= 0x02;
	if(bPf2 && !(bP23 && bPri03) && !(bP01 && !bPri2) && !bSf3)
		sSelect |= 0x04;
	if(bSf3)
		sSelect |= 0x08;
	if(!bP01 && !bP23 && !bPf01 && !bPf23)
		sSelect |= PRIORITY_SELECT_BAK;

	return sSelect;
}

/* Colors one color clock that has at least one player or missile on it. The
   selected color registers are ORed together ($00 when nothing is selected);
   the background layer keeps the rendered pixel (COLBK or a GTIA mode 9-11
   color). Missiles count as their players, or as PF3 when the fifth player is
   enabled (AHRM 6.7). In hires modes the priority logic sees PF2, and the PF1
   luminance is impressed on the 1-bits on top of any object (AHRM 6.8). */
static void AtariIo_ResolvePriorityClock(
	_6502_Context_t *pContext,
	u8 cPlayers,
	u8 cMissiles,
	u8 cPrior,
	u8 cSpecial,
	u8 *pLinePriorityData,
	u8 *pLineDestination,
	u32 lStartX)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 bFifthPlayer = (cPrior & 0x10) && cMissiles;
	u32 lPixel;

	if(!(cPrior & 0x10))
	{
		cPlayers |= cMissiles;
	}

	for(lPixel = lStartX; lPixel < lStartX + 2; lPixel++)
	{
		u8 cPlayfields = pLinePriorityData[lPixel] & (PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3);
		u8 bHiresBit = 0;
		u8 cColor = 0;
		u16 sSelect;

		if(cSpecial && cPlayfields)
		{
			bHiresBit = (cPlayfields & PRIO_PF1) != 0;
			cPlayfields = PRIO_PF2;
		}

		if(bFifthPlayer)
		{
			cPlayfields |= PRIO_PF3;
		}

		sSelect = AtariIo_PrioritySelect(cPrior, cPlayers, cPlayfields);

		if(sSelect & 0x10)
			cColor |= SRAM[IO_COLPM0_TRIG2];
		if(sSelect & 0x20)
			cColor |= SRAM[IO_COLPM1_TRIG3];
		if(sSelect & 0x40)
			cColor |= SRAM[IO_COLPM2_PAL];
		if(sSelect & 0x80)
			cColor |= SRAM[IO_COLPM3];
		if(sSelect & 0x01)
			cColor |= SRAM[IO_COLPF0];
		if(sSelect & 0x02)
			cColor |= SRAM[IO_COLPF1];
		if(sSelect & 0x04)
			cColor |= SRAM[IO_COLPF2];
		if(sSelect & 0x08)
		{
			/* GTIA modes 9/11: the fifth player mixes with the playfield as
			 * if PF3 replaced COLBK (AHRM 6.9). */
			u8 cGtiaPixel = pIoData->tDrawLineData.aGtiaPixels[lPixel >> 1];

			if((cPrior & 0xc0) == 0x40)
				cColor |= SRAM[IO_COLPF3] | cGtiaPixel;
			else if((cPrior & 0xc0) == 0xc0)
				cColor |= cGtiaPixel ? (u8)(SRAM[IO_COLPF3] | (cGtiaPixel << 4)) : (u8)(SRAM[IO_COLPF3] & 0xf0);
			else
				cColor |= SRAM[IO_COLPF3];
		}
		if(sSelect & PRIORITY_SELECT_BAK)
			cColor |= pLineDestination[lPixel];

		if(bHiresBit)
		{
			cColor = (cColor & 0xf0) | (SRAM[IO_COLPF1] & 0x0f);
		}

		pLineDestination[lPixel] = cColor;
	}
}

static void AtariIo_ResetPmgClockState(DrawLineData_t *pDrawLineData)
{
	pDrawLineData->cPmgFirstVisibleSpan = 1;
	memset(pDrawLineData->aPlayerPmgShift, 0, sizeof(pDrawLineData->aPlayerPmgShift));
	memset(pDrawLineData->aPlayerPmgState, 0, sizeof(pDrawLineData->aPlayerPmgState));
	memset(pDrawLineData->aMissilePmgShift, 0, sizeof(pDrawLineData->aMissilePmgShift));
	memset(pDrawLineData->aMissilePmgState, 0, sizeof(pDrawLineData->aMissilePmgState));
}

static u8 AtariIo_DrawPlayerSpan(
	u8 cColor,
	u8 cSize,
	u8 cData,
	u8 cPriorityMask,
	u8 cPriority,
	u8 *pLinePriorityData,
	u8 *pLineDestination,
	u32 lStartX,
	u32 lSpanStartX,
	u32 lSpanEndX,
	u8 cSpecial,
	u8 cOverlap)
{
	u8 cCollision = 0;
	u8 cMask = 0x80;
	u32 lStep = AtariIo_PlayerStep(cSize);
	u32 lPixelStart = lStartX;

	while(cMask)
	{
		if(cData & cMask)
		{
			u32 lSegmentEnd = lPixelStart + lStep;
			u32 lDrawStart = MAX(lPixelStart, lSpanStartX);
			u32 lDrawEnd = MIN(lSegmentEnd, lSpanEndX);
			u32 lPixel;

			for(lPixel = lDrawStart; lPixel < lDrawEnd; lPixel++)
			{
				u8 cPixelPriority = pLinePriorityData[lPixel];

				if(cOverlap && (cPixelPriority & cOverlap))
				{
					if(cSpecial && (cPixelPriority & PRIO_PF1))
					{
						pLineDestination[lPixel] |= cColor & 0xf0;
					}
					else if(!(cPixelPriority & cPriorityMask))
					{
						pLineDestination[lPixel] |= cColor;
					}
				}
				else
				{
					if(cSpecial && (cPixelPriority & PRIO_PF1))
					{
						pLineDestination[lPixel] = (pLineDestination[lPixel] & 0x0f) | (cColor & 0xf0);
					}
					else if(!(cPixelPriority & cPriorityMask))
					{
						pLineDestination[lPixel] = cColor;
					}
				}

				pLinePriorityData[lPixel] = cPixelPriority | cPriority;
				cCollision |= pLinePriorityData[lPixel];
			}
		}

		lPixelStart += lStep;
		cMask >>= 1;
	}

	if(cSpecial)
	{
		cCollision = (cCollision & ~(PRIO_PF1 | PRIO_PF2)) | (cCollision & PRIO_PF1 ? PRIO_PF2 : 0);
	}

	return cCollision;
}

static u8 AtariIo_DrawMissileSpan(
	u8 cNumber,
	u8 cColor,
	u8 cSize,
	u8 cData,
	u8 cPriorityMask,
	u8 *pLinePriorityData,
	u8 *pLineDestination,
	u32 lStartX,
	u32 lSpanStartX,
	u32 lSpanEndX,
	u8 cSpecial)
{
	u8 cCollision = 0;
	u8 cShift = (cNumber & 0x03) << 1;
	u8 cMask = 0x02 << cShift;
	u32 lWidth = AtariIo_MissileWidth(cNumber, cSize);
	u32 lPixelStart = lStartX;
	u32 i;

	for(i = 0; i < 2; i++)
	{
		if(cData & cMask)
		{
			u32 lSegmentEnd = lPixelStart + lWidth;
			u32 lDrawStart = MAX(lPixelStart, lSpanStartX);
			u32 lDrawEnd = MIN(lSegmentEnd, lSpanEndX);
			u32 lPixel;

			for(lPixel = lDrawStart; lPixel < lDrawEnd; lPixel++)
			{
				u8 cPixelPriority = pLinePriorityData[lPixel];

				if(cSpecial && (cPixelPriority & PRIO_PF1))
				{
					pLineDestination[lPixel] = (pLineDestination[lPixel] & 0x0f) | (cColor & 0xf0);
				}
				else if(!(cPixelPriority & cPriorityMask))
				{
					pLineDestination[lPixel] = cColor;
				}

				cCollision |= cPixelPriority;
			}
		}

		lPixelStart += lWidth;
		cMask >>= 1;
	}

	if(cSpecial)
	{
		cCollision = (cCollision & ~(PRIO_PF1 | PRIO_PF2)) | (cCollision & PRIO_PF1 ? PRIO_PF2 : 0);
	}

	return cCollision;
}

static void AtariIo_DrawPlayerMissilesClock(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llLineStartCycle = pIoData->llDisplayListFetchCycle;
	u32 lSpanStartX;
	u32 lSpanEndX;
	u32 lVisibleSpanStartX;
	u32 lClockX;
	u32 lDisplayLine = pIoData->tVideoData.lCurrentDisplayLine;
	u8 *pLineDestination;
	u8 *pLinePriorityData;
	u8 cPrior;
	u8 cData;
	u8 cHpos;
	u8 cCollision;
	u8 cSpecial;
	u8 cLeadingSpan;
	u8 *pPlayerShift;
	u8 *pPlayerState;
	u8 *pMissileShift;
	u8 *pMissileState;
	u8 aPlayerCollision[4] = {0, 0, 0, 0};
	u8 aMissileCollision[4] = {0, 0, 0, 0};

	/* Lines 0-7 and 248+ are vertical blank: GTIA shows no players or
	 * missiles there and registers no collisions (AHRM 6.6). */
	if(lDisplayLine < 8 || lDisplayLine >= 248 || pIoData->llCycle < llLineStartCycle)
	{
		return;
	}

	lSpanStartX = ACTIVE_LINE_HSYNC_PIXELS + (u32)(pIoData->llCycle - llLineStartCycle) * 4;
	if(lSpanStartX >= PIXELS_PER_LINE)
	{
		return;
	}

	lSpanEndX = MIN(lSpanStartX + 4, PIXELS_PER_LINE);
	lVisibleSpanStartX = lSpanStartX;
	pLineDestination =
		(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
		lDisplayLine * PIXELS_PER_LINE;
	pLinePriorityData =
		pIoData->tVideoData.pPriorityData +
		lDisplayLine * PIXELS_PER_LINE;

	cPrior = SRAM[IO_PRIOR];
	cSpecial =
		((pIoData->cCurrentDisplayListCommand & 0x0f) == 0x02 ||
		 (pIoData->cCurrentDisplayListCommand & 0x0f) == 0x03 ||
		 (pIoData->cCurrentDisplayListCommand & 0x0f) == 0x0f) &&
		(cPrior & 0xc0) == 0;
	cLeadingSpan = pIoData->tDrawLineData.cPmgFirstVisibleSpan;
	pPlayerShift = pIoData->tDrawLineData.aPlayerPmgShift;
	pPlayerState = pIoData->tDrawLineData.aPlayerPmgState;
	pMissileShift = pIoData->tDrawLineData.aMissilePmgShift;
	pMissileState = pIoData->tDrawLineData.aMissilePmgState;

	// Keep the order of the players being drawn!

	if(cLeadingSpan)
	{
		for(lClockX = 0; lClockX < lVisibleSpanStartX; lClockX += 2)
		{
			cData = SRAM[IO_GRAFP3_TRIG0];
			cHpos = SRAM[IO_HPOSP3_M3PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadPlayerShift(&pPlayerShift[3], &pPlayerState[3], cData);
			}
			AtariIo_AdvancePlayerShift(&pPlayerShift[3], &pPlayerState[3], SRAM[IO_SIZEP3_M3PL]);

			cData = SRAM[IO_GRAFP2_P3PL];
			cHpos = SRAM[IO_HPOSP2_M2PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadPlayerShift(&pPlayerShift[2], &pPlayerState[2], cData);
			}
			AtariIo_AdvancePlayerShift(&pPlayerShift[2], &pPlayerState[2], SRAM[IO_SIZEP2_M2PL]);

			cData = SRAM[IO_GRAFP1_P2PL];
			cHpos = SRAM[IO_HPOSP1_M1PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadPlayerShift(&pPlayerShift[1], &pPlayerState[1], cData);
			}
			AtariIo_AdvancePlayerShift(&pPlayerShift[1], &pPlayerState[1], SRAM[IO_SIZEP1_M1PL]);

			cData = SRAM[IO_GRAFP0_P1PL];
			cHpos = SRAM[IO_HPOSP0_M0PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadPlayerShift(&pPlayerShift[0], &pPlayerState[0], cData);
			}
			AtariIo_AdvancePlayerShift(&pPlayerShift[0], &pPlayerState[0], SRAM[IO_SIZEP0_M0PL]);

			cData = (SRAM[IO_GRAFM_TRIG1] & 0xc0) >> 6;
			cHpos = SRAM[IO_HPOSM3_P3PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadMissileShift(&pMissileShift[3], &pMissileState[3], cData);
			}
			AtariIo_AdvanceMissileShift(&pMissileShift[3], &pMissileState[3], 3, SRAM[IO_SIZEM_P0PL]);

			cData = (SRAM[IO_GRAFM_TRIG1] & 0x30) >> 4;
			cHpos = SRAM[IO_HPOSM2_P2PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadMissileShift(&pMissileShift[2], &pMissileState[2], cData);
			}
			AtariIo_AdvanceMissileShift(&pMissileShift[2], &pMissileState[2], 2, SRAM[IO_SIZEM_P0PL]);

			cData = (SRAM[IO_GRAFM_TRIG1] & 0x0c) >> 2;
			cHpos = SRAM[IO_HPOSM1_P1PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadMissileShift(&pMissileShift[1], &pMissileState[1], cData);
			}
			AtariIo_AdvanceMissileShift(&pMissileShift[1], &pMissileState[1], 1, SRAM[IO_SIZEM_P0PL]);

			cData = SRAM[IO_GRAFM_TRIG1] & 0x03;
			cHpos = SRAM[IO_HPOSM0_P0PF];
			if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
			{
				AtariIo_ReloadMissileShift(&pMissileShift[0], &pMissileState[0], cData);
			}
			AtariIo_AdvanceMissileShift(&pMissileShift[0], &pMissileState[0], 0, SRAM[IO_SIZEM_P0PL]);
		}

		pIoData->tDrawLineData.cPmgFirstVisibleSpan = 0;
	}

	for(lClockX = lVisibleSpanStartX; lClockX < lSpanEndX; lClockX += 2)
	{
		u8 cPlayers = 0;
		u8 cMissiles = 0;
		/* Collisions register only at color clocks $22-$DD (AHRM 6.6); the
		 * line buffer holds two pixels per color clock. */
		u8 cCollisionMask = (lClockX >= 0x22 * 2 && lClockX < 0xde * 2) ? 0xff : 0x00;

		cData = SRAM[IO_GRAFP3_TRIG0];
		cHpos = SRAM[IO_HPOSP3_M3PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadPlayerShift(&pPlayerShift[3], &pPlayerState[3], cData);
		}
		if(pPlayerShift[3] & 0x80)
		{
			cPlayers |= 0x08;
			aPlayerCollision[3] |= (u8)(AtariIo_PlayerClockCollision(PRIO_PM3, pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvancePlayerShift(&pPlayerShift[3], &pPlayerState[3], SRAM[IO_SIZEP3_M3PL]);

		cData = SRAM[IO_GRAFP2_P3PL];
		cHpos = SRAM[IO_HPOSP2_M2PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadPlayerShift(&pPlayerShift[2], &pPlayerState[2], cData);
		}
		if(pPlayerShift[2] & 0x80)
		{
			cPlayers |= 0x04;
			aPlayerCollision[2] |= (u8)(AtariIo_PlayerClockCollision(PRIO_PM2, pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvancePlayerShift(&pPlayerShift[2], &pPlayerState[2], SRAM[IO_SIZEP2_M2PL]);

		cData = SRAM[IO_GRAFP1_P2PL];
		cHpos = SRAM[IO_HPOSP1_M1PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadPlayerShift(&pPlayerShift[1], &pPlayerState[1], cData);
		}
		if(pPlayerShift[1] & 0x80)
		{
			cPlayers |= 0x02;
			aPlayerCollision[1] |= (u8)(AtariIo_PlayerClockCollision(PRIO_PM1, pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvancePlayerShift(&pPlayerShift[1], &pPlayerState[1], SRAM[IO_SIZEP1_M1PL]);

		cData = SRAM[IO_GRAFP0_P1PL];
		cHpos = SRAM[IO_HPOSP0_M0PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadPlayerShift(&pPlayerShift[0], &pPlayerState[0], cData);
		}
		if(pPlayerShift[0] & 0x80)
		{
			cPlayers |= 0x01;
			aPlayerCollision[0] |= (u8)(AtariIo_PlayerClockCollision(PRIO_PM0, pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvancePlayerShift(&pPlayerShift[0], &pPlayerState[0], SRAM[IO_SIZEP0_M0PL]);

		cData = (SRAM[IO_GRAFM_TRIG1] & 0xc0) >> 6;
		cHpos = SRAM[IO_HPOSM3_P3PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadMissileShift(&pMissileShift[3], &pMissileState[3], cData);
		}
		if(pMissileShift[3] & 0x02)
		{
			cMissiles |= 0x08;
			aMissileCollision[3] |= (u8)(AtariIo_MissileClockCollision(pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvanceMissileShift(&pMissileShift[3], &pMissileState[3], 3, SRAM[IO_SIZEM_P0PL]);

		cData = (SRAM[IO_GRAFM_TRIG1] & 0x30) >> 4;
		cHpos = SRAM[IO_HPOSM2_P2PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadMissileShift(&pMissileShift[2], &pMissileState[2], cData);
		}
		if(pMissileShift[2] & 0x02)
		{
			cMissiles |= 0x04;
			aMissileCollision[2] |= (u8)(AtariIo_MissileClockCollision(pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvanceMissileShift(&pMissileShift[2], &pMissileState[2], 2, SRAM[IO_SIZEM_P0PL]);

		cData = (SRAM[IO_GRAFM_TRIG1] & 0x0c) >> 2;
		cHpos = SRAM[IO_HPOSM1_P1PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadMissileShift(&pMissileShift[1], &pMissileState[1], cData);
		}
		if(pMissileShift[1] & 0x02)
		{
			cMissiles |= 0x02;
			aMissileCollision[1] |= (u8)(AtariIo_MissileClockCollision(pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvanceMissileShift(&pMissileShift[1], &pMissileState[1], 1, SRAM[IO_SIZEM_P0PL]);

		cData = SRAM[IO_GRAFM_TRIG1] & 0x03;
		cHpos = SRAM[IO_HPOSM0_P0PF];
		if(lClockX == AtariIo_PmgStartX(cHpos) && cData)
		{
			AtariIo_ReloadMissileShift(&pMissileShift[0], &pMissileState[0], cData);
		}
		if(pMissileShift[0] & 0x02)
		{
			cMissiles |= 0x01;
			aMissileCollision[0] |= (u8)(AtariIo_MissileClockCollision(pLinePriorityData, lClockX, cSpecial) & cCollisionMask);
		}
		AtariIo_AdvanceMissileShift(&pMissileShift[0], &pMissileState[0], 0, SRAM[IO_SIZEM_P0PL]);

		if(cPlayers | cMissiles)
		{
			AtariIo_ResolvePriorityClock(
				pContext,
				cPlayers,
				cMissiles,
				cPrior,
				cSpecial,
				pLinePriorityData,
				pLineDestination,
				lClockX);
		}
	}

	cCollision = aPlayerCollision[3];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSM3_P3PF] |= cCollision & 0x0f;
#endif

	cCollision = aPlayerCollision[2];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSM2_P2PF] |= cCollision & 0x0f;

	if(cCollision & PRIO_PM3)
	{
		RAM[IO_GRAFP2_P3PL] |= 0x04;
	}

	RAM[IO_GRAFP1_P2PL] |= (cCollision >> 4) & ~0x04;
#endif

	cCollision = aPlayerCollision[1];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSM1_P1PF] |= cCollision & 0x0f;

	if(cCollision & PRIO_PM3)
	{
		RAM[IO_GRAFP2_P3PL] |= 0x02;
	}

	if(cCollision & PRIO_PM2)
	{
		RAM[IO_GRAFP1_P2PL] |= 0x02;
	}

	RAM[IO_GRAFP0_P1PL] |= (cCollision >> 4) & ~0x02;
#endif

	cCollision = aPlayerCollision[0];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSM0_P0PF] |= cCollision & 0x0f;

	if(cCollision & PRIO_PM3)
	{
		RAM[IO_GRAFP2_P3PL] |= 0x01;
	}

	if(cCollision & PRIO_PM2)
	{
		RAM[IO_GRAFP1_P2PL] |= 0x01;
	}

	if(cCollision & PRIO_PM1)
	{
		RAM[IO_GRAFP0_P1PL] |= 0x01;
	}

	RAM[IO_SIZEM_P0PL] |= (cCollision >> 4) & ~0x01;
#endif

	cCollision = aMissileCollision[3];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSP3_M3PF] |= cCollision & 0x0f;
	RAM[IO_SIZEP3_M3PL] |= cCollision >> 4;
#endif

	cCollision = aMissileCollision[2];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSP2_M2PF] |= cCollision & 0x0f;
	RAM[IO_SIZEP2_M2PL] |= cCollision >> 4;
#endif

	cCollision = aMissileCollision[1];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSP1_M1PF] |= cCollision & 0x0f;
	RAM[IO_SIZEP1_M1PL] |= cCollision >> 4;
#endif

	cCollision = aMissileCollision[0];
#ifndef DISABLE_COLLISIONS
	RAM[IO_HPOSP0_M0PF] |= cCollision & 0x0f;
	RAM[IO_SIZEP0_M0PL] |= cCollision >> 4;
#endif
}

void AtariIoDrawPlayerMissiles(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cData;
	u8 *pDestination;
	u8 *pPriorityData;
	u8 cPriorityMask;
	u8 cCollision;

	if(pIoData->tVideoData.lCurrentDisplayLine >= 248)
	{
		return;
	}

	// Keep the order of the players being drawn!

	// Player 3

	cData = SRAM[IO_GRAFP3_TRIG0];

	if(cData)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSP3_M3PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSP3_M3PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawPlayer(
			SRAM[IO_COLPM3],
			SRAM[IO_SIZEP3_M3PL],
			cData,
			cPriorityMask,
			PRIO_PM3,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0,
			0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSM3_P3PF] |= cCollision & 0x0f;
#endif
	}

	// Player 2

	cData = SRAM[IO_GRAFP2_P3PL];

	if(cData)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSP2_M2PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSP2_M2PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			cPriorityMask = PRIO_PM0 | PRIO_PM1;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0 | PRIO_PM1;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0 | PRIO_PM1;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawPlayer(
			SRAM[IO_COLPM2_PAL],
			SRAM[IO_SIZEP2_M2PL],
			cData,
			cPriorityMask,
			PRIO_PM2,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0,
			(SRAM[IO_PRIOR] & 0x20) ? PRIO_PM3 : 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSM2_P2PF] |= cCollision & 0x0f;

		if(cCollision & PRIO_PM3)
		{
			RAM[IO_GRAFP2_P3PL] |= 0x04;
		}

		RAM[IO_GRAFP1_P2PL] |= (cCollision >> 4) & ~0x04;
#endif
	}

	// Player 1

	cData = SRAM[IO_GRAFP1_P2PL];

	if(cData)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSP1_M1PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSP1_M1PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & (0x01 | 0x02))
		{
			cPriorityMask = PRIO_PM0;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawPlayer(
			SRAM[IO_COLPM1_TRIG3],
			SRAM[IO_SIZEP1_M1PL],
			cData,
			cPriorityMask,
			PRIO_PM1,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0,
			0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSM1_P1PF] |= cCollision & 0x0f;

		if(cCollision & PRIO_PM3)
		{
			RAM[IO_GRAFP2_P3PL] |= 0x02;
		}

		if(cCollision & PRIO_PM2)
		{
			RAM[IO_GRAFP1_P2PL] |= 0x02;
		}

		RAM[IO_GRAFP0_P1PL] |= (cCollision >> 4) & ~0x02;
#endif
	}

	// Player 0

	cData = SRAM[IO_GRAFP0_P1PL];

	if(cData)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSP0_M0PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSP0_M0PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x04)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			cPriorityMask = PRIO_PF0 | PRIO_PF1;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawPlayer(
			SRAM[IO_COLPM0_TRIG2],
			SRAM[IO_SIZEP0_M0PL],
			cData,
			cPriorityMask,
			PRIO_PM0,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0,
			(SRAM[IO_PRIOR] & 0x20) ? PRIO_PM1 : 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSM0_P0PF] |= cCollision & 0x0f;

		if(cCollision & PRIO_PM3)
		{
			RAM[IO_GRAFP2_P3PL] |= 0x01;
		}

		if(cCollision & PRIO_PM2)
		{
			RAM[IO_GRAFP1_P2PL] |= 0x01;
		}

		if(cCollision & PRIO_PM1)
		{
			RAM[IO_GRAFP0_P1PL] |= 0x01;
		}

		RAM[IO_SIZEM_P0PL] |= (cCollision >> 4) & ~0x01;
#endif
	}

	// All missiles

	cData = SRAM[IO_GRAFM_TRIG1];

	// Missile 3

	if(cData & 0xc0)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSM3_P3PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSM3_P3PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1;
			}
			else
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = 0x00;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0 | PRIO_PM1 | PRIO_PM2;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawMissile(
			3,
			SRAM[IO_PRIOR] & 0x10 ? SRAM[IO_COLPF3] : SRAM[IO_COLPM3],
			SRAM[IO_SIZEM_P0PL],
			cData,
			cPriorityMask,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSP3_M3PF] |= cCollision & 0x0f;
		RAM[IO_SIZEP3_M3PL] |= cCollision >> 4;
#endif
	}

	// Missile 2

	if(cData & 0x30)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSM2_P2PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSM2_P2PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PM0 | PRIO_PM1;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1;
			}
			else
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = 0x00;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0 | PRIO_PM1;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0 | PRIO_PM1;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawMissile(
			2,
			SRAM[IO_PRIOR] & 0x10 ? SRAM[IO_COLPF3] : SRAM[IO_COLPM2_PAL],
			SRAM[IO_SIZEM_P0PL],
			cData,
			cPriorityMask,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSP2_M2PF] |= cCollision & 0x0f;
		RAM[IO_SIZEP2_M2PL] |= cCollision >> 4;
#endif
	}

	// Missile 1

	if(cData & 0x0c)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSM1_P1PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSM1_P1PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PM0;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1;
			}
			else
				cPriorityMask = PRIO_PM0;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = 0x00;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3 | PRIO_PM0;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PM0;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawMissile(
			1,
			SRAM[IO_PRIOR] & 0x10 ? SRAM[IO_COLPF3] : SRAM[IO_COLPM1_TRIG3],
			SRAM[IO_SIZEM_P0PL],
			cData,
			cPriorityMask,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSP1_M1PF] |= cCollision & 0x0f;
		RAM[IO_SIZEP1_M1PL] |= cCollision >> 4;
#endif
	}

	// Missile 0

	if(cData & 0x03)
	{
		pDestination =
			AtariIo_PmgStartX(SRAM[IO_HPOSM0_P0PF]) +
			(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		pPriorityData =
			AtariIo_PmgStartX(SRAM[IO_HPOSM0_P0PF]) +
			pIoData->tVideoData.pPriorityData +
			pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE;

		if(SRAM[IO_PRIOR] & 0x01)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = 0x00;
		}
		else if(SRAM[IO_PRIOR] & 0x02)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1;
			}
			else
				cPriorityMask = 0x00;
		}
		else if(SRAM[IO_PRIOR] & 0x04)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = 0x00;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1 | PRIO_PF2 | PRIO_PF3;
		}
		else if(SRAM[IO_PRIOR] & 0x08)
		{
			if(SRAM[IO_PRIOR] & 0x10)
			{
				cPriorityMask = PRIO_PM0 | PRIO_PM1 | PRIO_PM2 | PRIO_PM3;
			}
			else
				cPriorityMask = PRIO_PF0 | PRIO_PF1;
		}
		else
		{
			cPriorityMask = 0x00;
		}

		cCollision = AtariIo_DrawMissile(
			0,
			SRAM[IO_PRIOR] & 0x10 ? SRAM[IO_COLPF3] : SRAM[IO_COLPM0_TRIG2],
			SRAM[IO_SIZEM_P0PL],
			cData,
			cPriorityMask,
			pPriorityData,
			pDestination,
			((pIoData->cCurrentDisplayListCommand & 0xf) == 0x02 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x03 ||
			 (pIoData->cCurrentDisplayListCommand & 0xf) == 0x0f) &&
				(SRAM[IO_PRIOR] & 0xc0) == 0);
#ifndef DISABLE_COLLISIONS
		RAM[IO_HPOSP0_M0PF] |= cCollision & 0x0f;
		RAM[IO_SIZEP0_M0PL] |= cCollision >> 4;
#endif
	}
}

void AtariIoDrawScreen(
	_6502_Context_t *pContext,
	SDL_Surface *pSdlScreenSurface,
	u32 lScreenWidth,
	u32 lScreenHeight)
{
	SDL_Rect tRect;
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	tRect.x = NORMAL_PLAYFIELD_START_X_PIXELS -
		(((s32)lScreenWidth - NORMAL_PLAYFIELD_WIDTH_PIXELS) / 2);
	tRect.y = 8;
	tRect.w = lScreenWidth;
	tRect.h = lScreenHeight;

	/* If the SDL screen matches the requested Atari viewport size, do a regular blit. */
	if(pSdlScreenSurface->w == (int)lScreenWidth && pSdlScreenSurface->h == (int)lScreenHeight)
	{
		SDL_BlitSurface(pIoData->tVideoData.pSdlAtariSurface, &tRect, pSdlScreenSurface, NULL);
		return;
	}

	/* Otherwise, blit the Atari viewport into a format-matching intermediate surface, then scale. */
	{
		static SDL_Surface *pViewportSurface = NULL;
		static u32 lViewportWidth = 0;
		static u32 lViewportHeight = 0;
		static u32 lViewportBpp = 0;
		static u32 lViewportRmask = 0;
		static u32 lViewportGmask = 0;
		static u32 lViewportBmask = 0;
		static u32 lViewportAmask = 0;

		u32 lDesiredBpp = (u32)pSdlScreenSurface->format->BitsPerPixel;
		u32 lDesiredRmask = (u32)pSdlScreenSurface->format->Rmask;
		u32 lDesiredGmask = (u32)pSdlScreenSurface->format->Gmask;
		u32 lDesiredBmask = (u32)pSdlScreenSurface->format->Bmask;
		u32 lDesiredAmask = (u32)pSdlScreenSurface->format->Amask;

		if(pViewportSurface == NULL ||
		   lViewportWidth != lScreenWidth ||
		   lViewportHeight != lScreenHeight ||
		   lViewportBpp != lDesiredBpp ||
		   lViewportRmask != lDesiredRmask ||
		   lViewportGmask != lDesiredGmask ||
		   lViewportBmask != lDesiredBmask ||
		   lViewportAmask != lDesiredAmask)
		{
			if(pViewportSurface)
			{
				SDL_FreeSurface(pViewportSurface);
			}

			pViewportSurface = SDL_CreateRGBSurface(
				SDL_SWSURFACE,
				(int)lScreenWidth,
				(int)lScreenHeight,
				(int)lDesiredBpp,
				lDesiredRmask,
				lDesiredGmask,
				lDesiredBmask,
				lDesiredAmask);

			lViewportWidth = lScreenWidth;
			lViewportHeight = lScreenHeight;
			lViewportBpp = lDesiredBpp;
			lViewportRmask = lDesiredRmask;
			lViewportGmask = lDesiredGmask;
			lViewportBmask = lDesiredBmask;
			lViewportAmask = lDesiredAmask;
		}

		if(pViewportSurface == NULL)
		{
			/* Last resort: no scaling, just attempt the original blit. */
			SDL_BlitSurface(pIoData->tVideoData.pSdlAtariSurface, &tRect, pSdlScreenSurface, NULL);
			return;
		}

		SDL_BlitSurface(pIoData->tVideoData.pSdlAtariSurface, &tRect, pViewportSurface, NULL);

		SDL_BlitScaled(pViewportSurface, NULL, pSdlScreenSurface, NULL);
	}
}

void AtariIoCycleTimedEventUpdate(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	pContext->llIoCycleTimedEventCycle = CYCLE_NEVER;
	pContext->llIoMasterTimedEventCycle = CYCLE_NEVER;
	pContext->llIoBeamTimedEventCycle = CYCLE_NEVER;

	if(!pIoData->bInDrawLine)
	{
		pContext->llIoMasterTimedEventCycle =
			MIN(pIoData->llDisplayListFetchCycle, pContext->llIoMasterTimedEventCycle);
	}

	pContext->llIoBeamTimedEventCycle =
		MIN(pIoData->llDliCycle, pContext->llIoBeamTimedEventCycle);

	pContext->llIoBeamTimedEventCycle =
		MIN(pIoData->llVbiCycle, pContext->llIoBeamTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llSerialOutputTransmissionDoneCycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llSerialOutputNeedDataCycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llSerialInputDataReadyCycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llTimer1Cycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llTimer2Cycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoMasterTimedEventCycle =
		MIN(pIoData->llTimer4Cycle, pContext->llIoMasterTimedEventCycle);

	pContext->llIoCycleTimedEventCycle = pContext->llIoMasterTimedEventCycle;
}

static void AtariIo_CycleTimedEvent(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u64 llMasterCycle = pContext->llCycleCounter;
	u64 llBeamCycle = pIoData->llCycle;

	if(!pIoData->bInDrawLine &&
	   pContext->llCycleCounter >= pIoData->llDisplayListFetchCycle)
	{
		if(pIoData->tVideoData.lCurrentDisplayLine == 0)
		{
			pIoData->llCycle = pIoData->llDisplayListFetchCycle;
		}

		pIoData->tDrawLineData.cPlayfieldDmaStealCount = 0;
		pIoData->tDrawLineData.cRefreshDmaPending = 0;
		pIoData->tDrawLineData.cDisplayListInstructionDmaPending = 0;
		pIoData->tDrawLineData.cDisplayListAddressDmaRemaining = 0;
		AtariIo_ResetPmgClockState(&pIoData->tDrawLineData);
		memset(pIoData->tDrawLineData.aScheduledPlayfieldDma, 0, sizeof(pIoData->tDrawLineData.aScheduledPlayfieldDma));
		memset(pIoData->tDrawLineData.aGtiaPixels, 0, sizeof(pIoData->tDrawLineData.aGtiaPixels));
		AtariIoResetNmiEnableTiming(pContext);

		AtariIoFetchLine(pContext);

		pIoData->bInDrawLine = 1;
		AtariIoCycleTimedEventUpdate(pContext);

		AtariIoDrawLine(pContext);
		AtariIoEvaluateModeLineEnd(pContext);
		pIoData->llDisplayListFetchCycle += CYCLES_PER_LINE;
		AtariIoAdvanceScanline(pContext);
		pIoData->bInDrawLine = 0;
	}

	if(llBeamCycle >= pIoData->llDliCycle)
	{
#ifdef VERBOSE_DL
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" DL: %3lu DLI\n", pIoData->tVideoData.lCurrentDisplayLine);
#endif
		/* NMIST is set at cycle 7 unconditionally (AHRM 4.8). */
		/* DLI/VBI status bits are mutually exclusive. */
		RAM[IO_NMIRES_NMIST] &= ~NMI_VBI;
		RAM[IO_NMIRES_NMIST] |= NMI_DLI;

		if(llBeamCycle > pIoData->llDliCycle)
		{
			/* NMI fires at cycle 8 (one cycle after NMIST at cycle 7). */
			NmiSourceTiming_t tDliTiming =
				AtariIoCurrentLineNmiSourceState(pIoData, NMI_DLI);
			if(tDliTiming.cEnabled)
			{
				if(tDliTiming.cDelayOneCycle && llBeamCycle == pIoData->llDliCycle + 1)
				{
					pIoData->cNmienEnabledOnCycle7Mask &= (u8)~NMI_DLI;
					pIoData->llDliCycle = llBeamCycle; /* reschedule: NMI fires at llBeamCycle+1 */
				}
				else
				{
					_6502_Nmi(pContext);
					pIoData->llDliCycle = CYCLE_NEVER;
				}
			}
			else
			{
				pIoData->llDliCycle = CYCLE_NEVER;
			}
		}
	}

	if(llBeamCycle >= pIoData->llVbiCycle)
	{
#ifdef VERBOSE_DL
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" DL: %3lu VBI\n", pIoData->tVideoData.lCurrentDisplayLine);
#endif
		/* NMIST is set at cycle 7 unconditionally (AHRM 4.8). */
		/* DLI/VBI status bits are mutually exclusive. */
		RAM[IO_NMIRES_NMIST] &= ~NMI_DLI;
		RAM[IO_NMIRES_NMIST] |= NMI_VBI;

		if(llBeamCycle > pIoData->llVbiCycle)
		{
			/* NMI fires at cycle 8 (one cycle after NMIST at cycle 7). */
			NmiSourceTiming_t tVbiTiming =
				AtariIoCurrentLineNmiSourceState(pIoData, NMI_VBI);
			if(tVbiTiming.cEnabled)
			{
				if(tVbiTiming.cDelayOneCycle && llBeamCycle == pIoData->llVbiCycle + 1)
				{
					pIoData->cNmienEnabledOnCycle7Mask &= (u8)~NMI_VBI;
					pIoData->llVbiCycle = llBeamCycle; /* reschedule: NMI fires at llBeamCycle+1 */
				}
				else
				{
					_6502_Nmi(pContext);
					pIoData->llVbiCycle = CYCLE_NEVER;
				}
			}
			else
			{
				pIoData->llVbiCycle = CYCLE_NEVER;
			}
		}
	}

	if(llMasterCycle >= pIoData->llSerialOutputTransmissionDoneCycle)
	{
#ifdef VERBOSE_SIO
		printf("             [%16llu] SERIAL_OUTPUT_TRANSMISSION_DONE request!\n", pContext->llCycleCounter);
#endif
		Pokey_SetSerialOutputIdle(pContext, 1);

		pIoData->llSerialOutputTransmissionDoneCycle = CYCLE_NEVER;
	}

	if(llMasterCycle >= pIoData->llSerialOutputNeedDataCycle)
	{
#ifdef VERBOSE_SIO
		printf("             [%16llu] SERIAL_OUTPUT_DATA_NEEDED request!\n", pContext->llCycleCounter);
#endif
		Pokey_RaiseIrq(pContext, IRQ_SERIAL_OUTPUT_DATA_NEEDED);

		pIoData->llSerialOutputNeedDataCycle = CYCLE_NEVER;
	}

	if(llMasterCycle >= pIoData->llSerialInputDataReadyCycle)
	{
#ifdef VERBOSE_SIO
		printf("             [%16llu] SERIAL_INPUT_DATA_READY request!\n", pContext->llCycleCounter);
#endif
		pIoData->llSerialInputDataReadyCycle = CYCLE_NEVER;
		Pokey_SerialInputSync(pContext);
	}

	if(llMasterCycle >= pIoData->llTimer1Cycle)
	{
		u64 period = Pokey_TimerPeriodCpuCycles(pContext, 1);
#ifdef VERBOSE_SIO
		printf("             [%16llu] TIMER_1 request!\n", pContext->llCycleCounter);
#endif
		Pokey_RaiseIrq(pContext, IRQ_TIMER_1);

		if(period == 0)
		{
			pIoData->llTimer1Cycle = CYCLE_NEVER;
		}
		else
		{
			while(pIoData->llTimer1Cycle <= llMasterCycle)
			{
				pIoData->llTimer1Cycle += period;
			}
		}
	}

	if(llMasterCycle >= pIoData->llTimer2Cycle)
	{
		u64 period = Pokey_TimerPeriodCpuCycles(pContext, 2);
#ifdef VERBOSE_SIO
		printf("             [%16llu] TIMER_2 request!\n", pContext->llCycleCounter);
#endif
		Pokey_RaiseIrq(pContext, IRQ_TIMER_2);

		if(period == 0)
		{
			pIoData->llTimer2Cycle = CYCLE_NEVER;
		}
		else
		{
			while(pIoData->llTimer2Cycle <= llMasterCycle)
			{
				pIoData->llTimer2Cycle += period;
			}
		}
	}

	if(llMasterCycle >= pIoData->llTimer4Cycle)
	{
		u64 period = Pokey_TimerPeriodCpuCycles(pContext, 4);
#ifdef VERBOSE_SIO
		printf("             [%16llu] TIMER_4 request!\n", pContext->llCycleCounter);
#endif
		Pokey_RaiseIrq(pContext, IRQ_TIMER_4);

		if(period == 0)
		{
			pIoData->llTimer4Cycle = CYCLE_NEVER;
		}
		else
		{
			while(pIoData->llTimer4Cycle <= llMasterCycle)
			{
				pIoData->llTimer4Cycle += period;
			}
		}
	}

	Pokey_Sync(pContext, pContext->llCycleCounter);

	AtariIoCycleTimedEventUpdate(pContext);
}

/* The chips decode only the low address bits, so each register repeats
   across the chip's whole page: GTIA every $20 bytes, POKEY and ANTIC every
   $10, the PIA every 4 (AHRM 2.5, 4.1, 5.1, 6.1). The access functions use
   fixed register addresses, so every mirror shares the canonical state. */
static void AtariIo_SetIoWithMirrors(
	_6502_Context_t *pContext,
	u16 sAddress,
	u8 *(*AccessFunction)(_6502_Context_t *, u8 *))
{
	u16 sPage = sAddress & 0xff00;
	u16 sStride = 0x10;
	u16 sOffset;

	if(sPage == 0xd000)
	{
		sStride = 0x20;
	}
	else if(sPage == 0xd300)
	{
		sStride = 0x04;
	}

	for(sOffset = sAddress & (sStride - 1); sOffset < 0x100; sOffset += sStride)
	{
		_6502_SetIo(pContext, sPage | sOffset, AccessFunction);
	}
}

static const u16 m_aTriggerRegisters[4] =
	{IO_GRAFP3_TRIG0, IO_GRAFM_TRIG1, IO_COLPM0_TRIG2, IO_COLPM1_TRIG3};

/* With GRACTL bit 2 set the trigger registers latch: a press keeps reading 0
 * until the latch is released by clearing the bit (AHRM 6.11). */
void AtariIoSetTrigger(_6502_Context_t *pContext, u8 cIndex, u8 bPressed)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 cPhysical = bPressed ? 0 : 1;

	pIoData->aTrigPhysical[cIndex] = cPhysical;
	if(SRAM[IO_GRACTL] & 0x04)
	{
		if(cPhysical == 0)
		{
			pIoData->aTrigLatched[cIndex] = 0;
		}
		RAM[m_aTriggerRegisters[cIndex]] = pIoData->aTrigLatched[cIndex];
		return;
	}

	pIoData->aTrigLatched[cIndex] = cPhysical;
	RAM[m_aTriggerRegisters[cIndex]] = cPhysical;
}

/* Recomputes TRIG0-3; bInitializeLatch reloads the latches from the inputs. */
void AtariIoSyncTriggers(_6502_Context_t *pContext, u8 bInitializeLatch)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 bLatchEnabled = (SRAM[IO_GRACTL] & 0x04) != 0;
	u32 i;

	for(i = 0; i < 4; i++)
	{
		if(!bLatchEnabled || bInitializeLatch)
		{
			pIoData->aTrigLatched[i] = pIoData->aTrigPhysical[i];
		}
		RAM[m_aTriggerRegisters[i]] =
			bLatchEnabled ? pIoData->aTrigLatched[i] : pIoData->aTrigPhysical[i];
	}
}

void AtariIoOpen(_6502_Context_t *pContext, u32 lMode, char *pDiskFileName)
{
	AtariIoOpenMachine(pContext, lMode, pDiskFileName, ATARI_VIDEO_PAL, ATARI_MEMORY_64K);
}

/* PORTB bank bits (AHRM 2.7, Table 1); bit 5 enables the ANTIC window on the
   130XE and the COMPY expansions. */
static void AtariIo_OpenExtendedMemory(IoData_t *pIoData, AtariMemoryExpansion_t eMemoryExpansion)
{
	u32 lBanks;
	u8 cBit;

	switch(eMemoryExpansion)
	{
	case ATARI_MEMORY_130XE: pIoData->cBankMask = 0x0c; pIoData->bSeparateAnticWindow = 1; break;
	case ATARI_MEMORY_RAMBO_192K: pIoData->cBankMask = 0x4c; break;
	case ATARI_MEMORY_RAMBO_320K: pIoData->cBankMask = 0x6c; break;
	case ATARI_MEMORY_COMPY_320K: pIoData->cBankMask = 0xcc; pIoData->bSeparateAnticWindow = 1; break;
	case ATARI_MEMORY_RAMBO_576K: pIoData->cBankMask = 0x6e; break;
	case ATARI_MEMORY_COMPY_576K: pIoData->cBankMask = 0xce; pIoData->bSeparateAnticWindow = 1; break;
	case ATARI_MEMORY_RAMBO_1088K: pIoData->cBankMask = 0xee; break;
	default: return;
	}

	lBanks = 1;
	for(cBit = 0x01; cBit != 0; cBit <<= 1)
	{
		if(pIoData->cBankMask & cBit)
		{
			lBanks <<= 1;
		}
	}

	pIoData->pExtendedMemory = (u8 *)calloc(lBanks, 0x4000);
	pIoData->pMainWindow = (u8 *)calloc(1, 0x4000);
	if(pIoData->pExtendedMemory == NULL || pIoData->pMainWindow == NULL)
	{
		AtariIo_LogError("A8E: Out of memory allocating extended memory.\n");
		exit(1);
	}
}

void AtariIoOpenMachine(
	_6502_Context_t *pContext,
	u32 lMode,
	char *pDiskFileName,
	AtariVideoStandard_t eVideoStandard,
	AtariMemoryExpansion_t eMemoryExpansion)
{
	FILE *pFile;
	IoInitValue_t *pIoInitValue = m_aIoInitValues;
	IoData_t *pIoData;
	SDL_Surface *pSdlAtariSurface;

	if(lMode & 0x1)
	{
		m_cConsolHack = 0x07;
	}

	/* create an 8-bit indexed surface; masks must be zero or SDL will
	   refuse the format.  the previous masks were intended for a
	   32-bit surface and caused SDL_CreateRGBSurface to fail with ""
	   errors on macOS.  also print the SDL error text to help diagnose
	   problems in future. */
	pSdlAtariSurface = SDL_CreateRGBSurface(
		SDL_SWSURFACE,
		PIXELS_PER_LINE,
		LINES_PER_SCREEN_MAX,
		8,
		0, 0, 0, 0);

	if(pSdlAtariSurface == NULL)
	{
		fprintf(stderr, "SDL_CreateRGBSurface() failed: %s\n", SDL_GetError());
		exit(-1);
	}

	AtariIo_CreatePalette(eVideoStandard);

	SDL_SetPaletteColors(pSdlAtariSurface->format->palette, m_aAtariColors, 0, 256);

	pIoData = malloc(sizeof(IoData_t));
	if(pIoData == NULL)
	{
		AtariIo_LogError("A8E: Out of memory allocating IO state.\n");
		SDL_FreeSurface(pSdlAtariSurface);
		exit(1);
	}
	pContext->pIoData = pIoData;
	memset(pIoData, 0, sizeof(IoData_t));
	pIoData->eVideoStandard = eVideoStandard;
	pIoData->lLinesPerScreen = eVideoStandard == ATARI_VIDEO_NTSC ? LINES_PER_SCREEN_NTSC : LINES_PER_SCREEN_PAL;
	AtariIo_OpenExtendedMemory(pIoData, eMemoryExpansion);

	pIoData->pBasicRom = malloc(0x2000);
	pIoData->pOsRom = malloc(0x1000);
	pIoData->pSelfTestRom = malloc(0x0800);
	pIoData->pFloatingPointRom = malloc(0x2800);
	if(pIoData->pBasicRom == NULL || pIoData->pOsRom == NULL ||
	   pIoData->pSelfTestRom == NULL || pIoData->pFloatingPointRom == NULL)
	{
		AtariIo_LogError("A8E: Out of memory allocating ROM buffers.\n");
		exit(1);
	}

	pFile = fopen("ATARIBAS.ROM", "rb");
	if(!pFile)
	{
		AtariIo_FatalMissingRom("ATARIBAS.ROM");
	}
	AtariIo_ReadRomOrDie(pFile, "ATARIBAS.ROM", pIoData->pBasicRom, 0x2000);
	AtariIo_CloseFileOrDie(pFile, "ATARIBAS.ROM");

	pFile = fopen("ATARIXL.ROM", "rb");
	if(!pFile)
	{
		AtariIo_FatalMissingRom("ATARIXL.ROM");
	}
	AtariIo_ReadRomOrDie(pFile, "ATARIXL.ROM", pIoData->pOsRom, 0x1000);
	memcpy(&RAM[0xc000], pIoData->pOsRom, 0x1000);
	AtariIo_ReadRomOrDie(pFile, "ATARIXL.ROM", pIoData->pSelfTestRom, 0x0800);
	AtariIo_ReadRomOrDie(pFile, "ATARIXL.ROM", pIoData->pFloatingPointRom, 0x2800);
	memcpy(&RAM[0xd800], pIoData->pFloatingPointRom, 0x2800);
	AtariIo_CloseFileOrDie(pFile, "ATARIXL.ROM");

	/* The PIA powers up in its reset state: port B is all inputs and the
	   pull-ups map the OS ROM in and BASIC and self-test out (AHRM 2.6). */
	_6502_SetRom(pContext, 0xc000, 0xcfff);
	_6502_SetRom(pContext, 0xd000, 0xd7ff);
	_6502_SetRom(pContext, 0xd800, 0xffff);

	pIoData->llDisplayListFetchCycle = 0;
	pIoData->llDliCycle = CYCLE_NEVER;
	pIoData->llVbiCycle = CYCLE_NEVER;
	pIoData->bChbaseTimingInitialized = 0;
	pIoData->llChbasePendingCycle = CYCLE_NEVER;
	pIoData->cModeLineRowCounter = 0;
	pIoData->cModeLineEndRow = 0;
	pIoData->bModeLineScrollExit = 0;
	pIoData->bModeLineExitDli = 0;
	pIoData->bModeLineEndsThisLine = 0;
	pIoData->llSerialOutputNeedDataCycle = CYCLE_NEVER;
	pIoData->llSerialOutputTransmissionDoneCycle = CYCLE_NEVER;
	pIoData->llSerialInputDataReadyCycle = CYCLE_NEVER;
	pIoData->llTimer1Cycle = CYCLE_NEVER;
	pIoData->llTimer2Cycle = CYCLE_NEVER;
	pIoData->llTimer4Cycle = CYCLE_NEVER;
	AtariIoCycleTimedEventUpdate(pContext);

	pIoData->tVideoData.pSdlAtariSurface = pSdlAtariSurface;

	/* Undecoded I/O addresses read $FF from the XL's pulled-up data bus
	   (AHRM 2.3), and ANTIC and POKEY drive $FF for their unassigned
	   registers (AHRM 4.1, 5.1). */
	memset(&RAM[0xd000], 0xff, 0x0800);

	while(pIoInitValue->sAddress != 0)
	{
		SRAM[pIoInitValue->sAddress] = pIoInitValue->cDefaultValueWrite;
		RAM[pIoInitValue->sAddress] = pIoInitValue->cDefaultValueRead;

		AtariIo_SetIoWithMirrors(
			pContext,
			pIoInitValue->sAddress,
			pIoInitValue->AccessFunction);

		pIoInitValue++;
	}

	/* Triggers 0-2 released; TRIG3 is the cartridge sense line and reads 0
	 * without a cartridge (AHRM 2.8). */
	pIoData->aTrigPhysical[0] = 1;
	pIoData->aTrigPhysical[1] = 1;
	pIoData->aTrigPhysical[2] = 1;
	pIoData->aTrigPhysical[3] = 0;
	AtariIoSyncTriggers(pContext, 1);

	/* $D014 identifies the GTIA: $01 for PAL, $0F for NTSC (AHRM 6.1). */
	RAM[IO_COLPM2_PAL] = eVideoStandard == ATARI_VIDEO_NTSC ? 0x0f : 0x01;

	pIoData->pDisk1 = (u8 *)malloc(MAX_DISK_SIZE);
	if(pIoData->pDisk1 == NULL)
	{
		AtariIo_LogError("A8E: Out of memory allocating disk buffer.\n");
		exit(1);
	}
	memset(pIoData->pDisk1, 0, MAX_DISK_SIZE);

	if(pDiskFileName)
	{
		pFile = fopen(pDiskFileName, "rb");

		if(pFile)
		{
			pIoData->lDiskSize = fread(pIoData->pDisk1, 1, MAX_DISK_SIZE, pFile);
			AtariIo_CloseFileOrWarn(pFile, pDiskFileName);

			if(IsXexFile(pDiskFileName))
			{
				u8 *pXexCopy = (u8 *)malloc(pIoData->lDiskSize);

				if(pXexCopy)
				{
					memcpy(pXexCopy, pIoData->pDisk1, pIoData->lDiskSize);
					if(!XexToAtr(pIoData->pDisk1, &pIoData->lDiskSize,
								 pXexCopy, pIoData->lDiskSize))
					{
						pIoData->lDiskSize = 0;
						AtariIo_LogError("A8E: Failed to convert XEX to ATR: %s\n",
										 pDiskFileName);
					}
					free(pXexCopy);
				}
				else
				{
					pIoData->lDiskSize = 0;
					AtariIo_LogError("A8E: Out of memory converting XEX: %s\n",
									 pDiskFileName);
				}
			}
#ifdef VERBOSE_SIO
			printf("Disk name: %s, size = %lu\n", pDiskFileName, pIoData->lDiskSize);
#endif
		}
	}

	pIoData->tVideoData.pPriorityData = (u8 *)malloc(PIXELS_PER_LINE * LINES_PER_SCREEN_MAX);

	if(pIoData->tVideoData.pPriorityData == NULL)
	{
		AtariIo_LogError("A8E: Out of memory allocating priority buffer.\n");
		exit(1);
	}

	memset(pIoData->tVideoData.pPriorityData, 0, PIXELS_PER_LINE * LINES_PER_SCREEN_MAX);

	pContext->IoCycleTimedEventFunction = AtariIo_CycleTimedEvent;

	srand(AtariIo_GetRandomSeed());

	Pokey_Init(pContext);
}

void AtariIoClose(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	Pokey_Close(pContext);

	SDL_FreeSurface(pIoData->tVideoData.pSdlAtariSurface);

	free(pIoData->tVideoData.pPriorityData);
	free(pIoData->pDisk1);
	free(pIoData->pBasicRom);
	free(pIoData->pOsRom);
	free(pIoData->pSelfTestRom);
	free(pIoData->pFloatingPointRom);
	free(pIoData->pExtendedMemory);
	free(pIoData->pMainWindow);
}

void AtariIoStatus(_6502_Context_t *pContext)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	printf("Atari IO status:\n\n");

	printf("CPU cycles: %llu\n\n", pContext->llCycleCounter);
	printf("Vertical line counter: %lu\n\n", pIoData->tVideoData.lCurrentDisplayLine);

	printf("NMIs\n");

	printf("DLI:                             %s, %s\n",
		   SRAM[IO_NMIEN] & NMI_DLI ? "enabled " : "disabled",
		   RAM[IO_NMIRES_NMIST] & NMI_DLI ? "requested" : "not requested");

	printf("VBI:                             %s, %s\n",
		   SRAM[IO_NMIEN] & NMI_VBI ? "enabled " : "disabled",
		   RAM[IO_NMIRES_NMIST] & NMI_VBI ? "requested" : "not requested");

	printf("Reset:                           %s, %s\n",
		   SRAM[IO_NMIEN] & NMI_RESET ? "enabled " : "disabled",
		   RAM[IO_NMIRES_NMIST] & NMI_RESET ? "requested" : "not requested");

	printf("\n");

	printf("IRQs\n");

	printf("Timer 1:                         %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_TIMER_1 ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_TIMER_1 ? "not pending" : "pending");

	printf("Timer 2:                         %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_TIMER_2 ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_TIMER_2 ? "not pending" : "pending");

	printf("Timer 4:                         %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_TIMER_4 ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_TIMER_4 ? "not pending" : "pending");

	printf("Serial output transmission done: %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE ? "not pending" : "pending");

	printf("Serial output data needed:       %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_DATA_NEEDED ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_SERIAL_OUTPUT_DATA_NEEDED ? "not pending" : "pending");

	printf("Serial input data ready:         %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_SERIAL_INPUT_DATA_READY ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_SERIAL_INPUT_DATA_READY ? "not pending" : "pending");

	printf("Other key pressed:               %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_OTHER_KEY_PRESSED ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_OTHER_KEY_PRESSED ? "not pending" : "pending");

	printf("Break key pressed:               %s, %s\n",
		   SRAM[IO_IRQEN_IRQST] & IRQ_BREAK_KEY_PRESSED ? "enabled " : "disabled",
		   RAM[IO_IRQEN_IRQST] & IRQ_BREAK_KEY_PRESSED ? "not pending" : "pending");

	printf("\n");

	printf("PORTA:                           %s, %s\n",
		   RAM[IO_PACTL] & 0x01 ? "enabled " : "disabled",
		   RAM[IO_PACTL] & 0x80 ? "pending" : "not pending");

	printf("PORTB:                           %s, %s\n",
		   RAM[IO_PBCTL] & 0x01 ? "enabled " : "disabled",
		   RAM[IO_PBCTL] & 0x80 ? "pending" : "not pending");

	printf("\n");
}

/* m_aKeyCodeTable is indexed by SDL 1.2 keysyms. SDL2 kept the character
   keys but moved the special keys to SDLK_SCANCODE_MASK codes. */
static u8 AtariIoKeyCodeForSym(SDL_Keycode tSym)
{
	switch(tSym)
	{
	case SDLK_F1: /* Help */
		return 0x11;
	case SDLK_F6: /* Caps */
	case SDLK_CAPSLOCK:
		return 0x3c;
	case SDLK_F7: /* Inverse */
		return 0x27;
	default:
		break;
	}

	/* guard against out-of-range SDL keysyms such as the macOS Command/LGUI
	   key which would otherwise index past the fixed-size lookup table. */
	if(tSym >= 0 && tSym < (SDL_Keycode)sizeof(m_aKeyCodeTable))
	{
		return m_aKeyCodeTable[tSym];
	}

	return 255;
}

void AtariIoKeyboardEvent(_6502_Context_t *pContext, SDL_KeyboardEvent *pKeyboardEvent)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

	/* POKEY has no auto-repeat: the OS repeats a key itself while SKSTAT
	   bit 2 shows it held (AHRM 5.8), so host repeats must not queue keys. */
	if(pKeyboardEvent->repeat)
	{
		return;
	}

	if(pKeyboardEvent->type == SDL_KEYDOWN)
	{
		switch(pKeyboardEvent->keysym.sym)
		{
		case SDLK_UP: // Joystick up  /  Shift: Atari cursor up (Ctrl+'-')
			AtariIoPressArrow(pContext, pIoData, pKeyboardEvent->keysym.mod, JOYSTICK_ARROW_UP_MASK, 0x0e);

			break;

		case SDLK_DOWN: // Joystick down  /  Shift: Atari cursor down (Ctrl+'=')
			AtariIoPressArrow(pContext, pIoData, pKeyboardEvent->keysym.mod, JOYSTICK_ARROW_DOWN_MASK, 0x0f);

			break;

		case SDLK_LEFT: // Joystick left  /  Shift: Atari cursor left (Ctrl+'+')
			AtariIoPressArrow(pContext, pIoData, pKeyboardEvent->keysym.mod, JOYSTICK_ARROW_LEFT_MASK, 0x06);

			break;

		case SDLK_RIGHT: // Joystick right  /  Shift: Atari cursor right (Ctrl+'*')
			AtariIoPressArrow(pContext, pIoData, pKeyboardEvent->keysym.mod, JOYSTICK_ARROW_RIGHT_MASK, 0x07);

			break;

		case SDLK_LALT: // Joystick trigger
			AtariIoSetTrigger(pContext, 0, 1);

			break;

		case SDLK_F2: // OPTION
			RAM[IO_CONSOL] &= ~0x4;

			break;

		case SDLK_F3: // SELECT
			RAM[IO_CONSOL] &= ~0x2;

			break;

		case SDLK_F4: // START
			RAM[IO_CONSOL] &= ~0x1;

			break;

		case SDLK_F5: // RESET
			AtariIoWarmReset(pContext, pIoData);

			break;

		case SDLK_F8: // BREAK
			Pokey_RaiseIrq(pContext, IRQ_BREAK_KEY_PRESSED);

			break;

		case SDLK_F11: // Insert new disk "D1.ATR"
		{
			FILE *pFile;

			pFile = fopen("D1.ATR", "rb");

			if(pFile)
			{
				pIoData->lDiskSize = fread(pIoData->pDisk1, 1, MAX_DISK_SIZE, pFile);
				AtariIo_CloseFileOrWarn(pFile, "D1.ATR");
#ifdef VERBOSE_SIO
				printf("Disk name: %s, size = %lu\n", "D1.ATR", pIoData->lDiskSize);
#endif
			}
		}

		break;

		case SDLK_LSHIFT: // SHIFT
		case SDLK_RSHIFT:
			RAM[IO_SKCTL_SKSTAT] &= ~0x08;

			break;

		default:
		{
			u8 cKeyCode = AtariIoKeyCodeForSym(pKeyboardEvent->keysym.sym);

			if(cKeyCode != 255)
			{
				if(pKeyboardEvent->keysym.mod & KMOD_CTRL)
				{
					cKeyCode |= 0x80;
				}

				if(pKeyboardEvent->keysym.mod & KMOD_SHIFT)
				{
					cKeyCode |= 0x40;
				}

				AtariIoQueueKeyCode(pContext, pIoData, cKeyCode);
			}
		}

		break;
		}
	}
	else if(pKeyboardEvent->type == SDL_KEYUP)
	{
		switch(pKeyboardEvent->keysym.sym)
		{
		case SDLK_UP: // Joystick up
			AtariIoReleaseArrow(pContext, pIoData, JOYSTICK_ARROW_UP_MASK);

			break;

		case SDLK_DOWN: // Joystick down
			AtariIoReleaseArrow(pContext, pIoData, JOYSTICK_ARROW_DOWN_MASK);

			break;

		case SDLK_LEFT: // Joystick left
			AtariIoReleaseArrow(pContext, pIoData, JOYSTICK_ARROW_LEFT_MASK);

			break;

		case SDLK_RIGHT: // Joystick right
			AtariIoReleaseArrow(pContext, pIoData, JOYSTICK_ARROW_RIGHT_MASK);

			break;

		case SDLK_LALT: // Joystick trigger
			AtariIoSetTrigger(pContext, 0, 0);

			break;

		case SDLK_F2: // OPTION
			RAM[IO_CONSOL] |= 0x4;

			break;

		case SDLK_F3: // SELECT
			RAM[IO_CONSOL] |= 0x2;

			break;

		case SDLK_F4: // START
			RAM[IO_CONSOL] |= 0x1;

			break;

		case SDLK_LSHIFT: // SHIFT
		case SDLK_RSHIFT:
			RAM[IO_SKCTL_SKSTAT] |= 0x08;

			break;
		default:
			if(AtariIoKeyCodeForSym(pKeyboardEvent->keysym.sym) != 255)
			{
				AtariIoReleaseKeyCode(pContext, pIoData);
			}

			break;
		}
	}
}
