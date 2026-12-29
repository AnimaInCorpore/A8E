/********************************************************************
*
*
*
* GTIA
*
* (c) 2004 Sascha Springer
*
*
*
*
********************************************************************/

#include <SDL2/SDL.h>

#include <stdio.h>
#include <string.h>

#include "6502.h"
#include "AtariIo.h"
#include "Antic.h"
#include "Gtia.h"
#include "Pokey.h"

/********************************************************************
*
*
* Variablen
*
*
********************************************************************/

u8 m_cConsolHack = 0x03;

/********************************************************************
*
*
* Funktionen
*
*
********************************************************************/

/***********************************************/
/* $D000 - $D0ff (GTIA) */
/***********************************************/

/* $D000 HPOSP0/M0PF */
u8 *Gtia_HPOSP0_M0PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSP0_M0PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSP0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSP0_M0PF];
}

/* $D001 HPOSP1/M1PF */
u8 *Gtia_HPOSP1_M1PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSP1_M1PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSP1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSP1_M1PF];
}

/* $D002 HPOSP2/M2PF */
u8 *Gtia_HPOSP2_M2PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSP2_M2PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSP2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSP2_M2PF];
}

/* $D003 HPOSP3/M3PF */
u8 *Gtia_HPOSP3_M3PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSP3_M3PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSP3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSP3_M3PF];
}

/* $D004 HPOSM0/P0PF */
u8 *Gtia_HPOSM0_P0PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSM0_P0PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSM0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSM0_P0PF];
}

/* $D005 HPOSM1/P1PF */
u8 *Gtia_HPOSM1_P1PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSM1_P1PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSM1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSM1_P1PF];
}

/* $D006 HPOSM2/P2PF */
u8 *Gtia_HPOSM2_P2PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSM2_P2PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSM2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSM2_P2PF];
}

/* $D007 HPOSM3/P3PF */
u8 *Gtia_HPOSM3_P3PF(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_HPOSM3_P3PF] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HPOSM3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HPOSM3_P3PF];
}

/* $D008 SIZEP0/M0PL */
u8 *Gtia_SIZEP0_M0PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_SIZEP0_M0PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SIZEP0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_SIZEP0_M0PL];
}

/* $D009 SIZEP1/M1PL */
u8 *Gtia_SIZEP1_M1PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_SIZEP1_M1PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SIZEP1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_SIZEP1_M1PL];
}

/* $D00A SIZEP2/M2PL */
u8 *Gtia_SIZEP2_M2PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_SIZEP2_M2PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SIZEP2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_SIZEP2_M2PL];
}

/* $D00B SIZEP3/M3PL */
u8 *Gtia_SIZEP3_M3PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_SIZEP3_M3PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SIZEP3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_SIZEP3_M3PL];
}

/* $D00C SIZEM/P0PL */
u8 *Gtia_SIZEM_P0PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_SIZEM_P0PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" SIZEM: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_SIZEM_P0PL];
}

/* $D00D GRAFP0/P1PL */
u8 *Gtia_GRAFP0_P1PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_GRAFP0_P1PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRAFP0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRAFP0_P1PL];
}

/* $D00E GRAFP1/P2PL */
u8 *Gtia_GRAFP1_P2PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_GRAFP1_P2PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRAFP1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRAFP1_P2PL];
}

/* $D00F GRAFP2/P3PL */
u8 *Gtia_GRAFP2_P3PL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_GRAFP2_P3PL] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRAFP2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRAFP2_P3PL];
}

/* $D010 GRAFP3/TRIG0 */
u8 *Gtia_GRAFP3_TRIG0(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_GRAFP3_TRIG0] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRAFP3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRAFP3_TRIG0];
}

/* $D011 GRAFM/TRIG1 */
u8 *Gtia_GRAFM_TRIG1(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_GRAFM_TRIG1] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRAFM: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRAFM_TRIG1];
}

/* $D012 COLPM0/TRIG2 */
u8 *Gtia_COLPM0_TRIG2(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPM0_TRIG2] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPM0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPM0_TRIG2];
}

/* $D013 COLPM1/TRIG3 */
u8 *Gtia_COLPM1_TRIG3(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPM1_TRIG3] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPM1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPM1_TRIG3];
}

/* $D014 COLPM2/PAL */
u8 *Gtia_COLPM2_PAL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPM2_PAL] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPM2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPM2_PAL];
}

/* $D015 COLPM3 */
u8 *Gtia_COLPM3(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPM3] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPM3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPM3];
}

/* $D016 COLPF0 */
u8 *Gtia_COLPF0(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPF0] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPF0: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPF0];
}

/* $D017 COLPF1 */
u8 *Gtia_COLPF1(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPF1] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPF1: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPF1];
}

/* $D018 COLPF2 */
u8 *Gtia_COLPF2(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPF2] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPF2: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPF2];
}

/* $D019 COLPF3 */
u8 *Gtia_COLPF3(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLPF3] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLPF3: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLPF3];
}

/* $D01A COLBK */
u8 *Gtia_COLBK(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_COLBK] = (*pValue & 0xfe);
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" COLBK: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_COLBK];
}

/* $D01B PRIOR */
u8 *Gtia_PRIOR(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_PRIOR] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" PRIOR: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_PRIOR];
}

/* $D01C VDELAY */
u8 *Gtia_VDELAY(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		SRAM[IO_VDELAY] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" VDELAY: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_VDELAY];
}

/* $D01D GRACTL */
u8 *Gtia_GRACTL(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		u8 bOldLatch = (SRAM[IO_GRACTL] & 0x04) != 0;
		u8 bNewLatch = (*pValue & 0x04) != 0;

		SRAM[IO_GRACTL] = *pValue;
		/* Clearing bit 2 releases the trigger latches; setting it starts
		 * latching from the current inputs (AHRM 6.11). */
		if(!bNewLatch || !bOldLatch)
		{
			AtariIoSyncTriggers(pContext, 1);
		}
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" GRACTL: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_GRACTL];
}

/* $D01E HITCLR */
u8 *Gtia_HITCLR(_6502_Context_t *pContext, u8 *pValue)
{
	if(pValue)
	{
		RAM[IO_HPOSP0_M0PF] = 0x00;
		RAM[IO_HPOSP1_M1PF] = 0x00;
		RAM[IO_HPOSP2_M2PF] = 0x00;
		RAM[IO_HPOSP3_M3PF] = 0x00;
		RAM[IO_HPOSM0_P0PF] = 0x00;
		RAM[IO_HPOSM1_P1PF] = 0x00;
		RAM[IO_HPOSM2_P2PF] = 0x00;
		RAM[IO_HPOSM3_P3PF] = 0x00;
		RAM[IO_SIZEP0_M0PL] = 0x00;
		RAM[IO_SIZEP1_M1PL] = 0x00;
		RAM[IO_SIZEP2_M2PL] = 0x00;
		RAM[IO_SIZEP3_M3PL] = 0x00;
		RAM[IO_SIZEM_P0PL] = 0x00;
		RAM[IO_GRAFP0_P1PL] = 0x00;
		RAM[IO_GRAFP1_P2PL] = 0x00;
		RAM[IO_GRAFP2_P3PL] = 0x00;

		SRAM[IO_HITCLR] = *pValue;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" HITCLR: %02X\n", *pValue);
#endif
	}

	return &RAM[IO_HITCLR];
}

/* $D01F CONSOL */
u8 *Gtia_CONSOL(_6502_Context_t *pContext, u8 *pValue)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;

#ifdef CONSOL_HACK
	if(pValue == NULL && pContext->tCpu.pc == 0xc49d)
	{
		return &m_cConsolHack;
	}
#endif
	if(pValue)
	{
		/* Bit 3 is the speaker line, which the XL mixes into its audio. */
		Pokey_Sync(pContext, AtariIoCurrentCycle(pContext));
		SRAM[IO_CONSOL] = *pValue & 0x0f;
#ifdef VERBOSE_REGISTER
		printf("             [%16llu]", pContext->llCycleCounter);
		printf(" CONSOL: %02X\n", *pValue);
#endif
	}

	/* Four pulled-up lines: a pressed key or a 1 written to CONSOL grounds a
	   line, and it reads 0 (AHRM 6.11, 14.3). RAM holds the keys. */
	pIoData->cReadValueConsol = (RAM[IO_CONSOL] | 0x08) & (u8)~SRAM[IO_CONSOL];

	return &pIoData->cReadValueConsol;
}

/********************************************************************
*
*
* Display output
*
* GTIA works on color clocks. On machine cycle w it sends color clocks
* 2w - 1 and 2w to the screen, so a register written by the CPU on that
* cycle takes effect as listed in AHRM 6.10, Table 18: colors at 2w - 1,
* PRIOR bits 0-5 at 2w, GRAFx at 2w + 1, PRIOR bits 6-7 at 2w + 2 and
* HPOSx and SIZEx at 2w + 3.
*
*
********************************************************************/

#define FIRST_VISIBLE_CLOCK 0x22
#define LAST_VISIBLE_CLOCK 0xdd

#define GTIA_MODE_LUMINANCES 1 /* PRIOR bits 6-7 */
#define GTIA_MODE_COLORS 2
#define GTIA_MODE_HUES 3

#define PRIORITY_SELECT_BAK 0x100

/* GTIA priority logic (AHRM 6.7). cPlayers holds P0-P3 in bits 0-3 and
   cPlayfields PF0-PF3 in bits 0-3. Returns the enabled layers: SF0-SF3 in
   bits 0-3, SP0-SP3 in bits 4-7 and the background SB in bit 8. With
   PRIOR[3:0] = 0 players and playfields mix; conflicting priority bits can
   turn every layer off (black). */
static u16 Gtia_PrioritySelect(u8 cPrior, u8 cPlayers, u8 cPlayfields)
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

/* Runs the player/missile comparators and shift registers for one color clock
 * and returns the objects that show: P0-P3 in bits 0-3, M0-M3 in bits 4-7.
 * A match loads the graphics on top of what is still being shifted out and
 * restarts the size state machine (AHRM 6.5). */
static u8 Gtia_StepObjects(_6502_Context_t *pContext, u32 lClock)
{
	GtiaOutput_t *pGtia = &((IoData_t *)pContext->pIoData)->tGtiaOutput;
	u8 cObjects = 0;
	u32 i;

	for(i = 0; i < 8; i++)
	{
		u8 cSize;

		if(pGtia->aPositionsAndSizes[i] == lClock)
		{
			pGtia->aShift[i] |= i < 4 ? SRAM[IO_GRAFP0_P1PL + i]
									  : (u8)(((SRAM[IO_GRAFM_TRIG1] >> (2 * (i - 4))) & 0x03) << 6);
			pGtia->aShiftState[i] = 0;
		}
		if(pGtia->aShift[i] == 0)
		{
			continue;
		}

		if(pGtia->aShift[i] & 0x80)
		{
			cObjects |= (u8)(1 << i);
		}
		cSize = i < 4 ? pGtia->aPositionsAndSizes[8 + i] : pGtia->aPositionsAndSizes[12] >> (2 * (i - 4));
		pGtia->aShiftState[i] = (pGtia->aShiftState[i] + 1) & cSize & 0x03;
		if(pGtia->aShiftState[i] == 0)
		{
			pGtia->aShift[i] = (u8)(pGtia->aShift[i] << 1);
		}
	}

	return cObjects;
}

/* Collisions use the raw object and playfield signals, independent of color
 * and priority (AHRM 6.6). */
static void Gtia_LatchCollisions(_6502_Context_t *pContext, u8 cObjects, u8 cPlayfields)
{
	u8 cPlayers = cObjects & 0x0f;
	u32 i;

	for(i = 0; i < 4; i++)
	{
		if(cObjects & (0x01 << i))
		{
			RAM[IO_HPOSM0_P0PF + i] |= cPlayfields;
			RAM[IO_SIZEM_P0PL + i] |= cPlayers & ~(0x01 << i);
		}
		if(cObjects & (0x10 << i))
		{
			RAM[IO_HPOSP0_M0PF + i] |= cPlayfields;
			RAM[IO_SIZEP0_M0PL + i] |= cPlayers;
		}
	}
}

/* Colors one color clock. cCode is its ANx code; cPixel is the 4-bit pixel of
 * the GTIA modes and bMuted says that its second half was background. */
static void Gtia_DrawColorClock(
	_6502_Context_t *pContext,
	u32 lClock,
	u8 cPrior,
	u8 cGtiaMode,
	u8 cCode,
	u8 cPixel,
	u8 bMuted,
	u8 cObjects)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	u8 *pDestination =
		(u8 *)pIoData->tVideoData.pSdlAtariSurface->pixels +
		pIoData->tVideoData.lCurrentDisplayLine * PIXELS_PER_LINE + 2 * lClock;
	u8 cPlayers = cObjects & 0x0f;
	u8 cMissiles = cObjects >> 4;
	u8 cPlayfields = 0;
	u8 cLuminanceBits = 0;
	u8 cBackground = SRAM[IO_COLBK];
	u8 cFifthPlayer = SRAM[IO_COLPF3];
	u8 cColor = 0;
	u16 sSelect;
	u32 i;

	switch(cGtiaMode)
	{
	case 0:
		if(cCode & 0x04)
		{
			if(pIoData->tGtiaOutput.bHires)
			{
				/* The priority logic sees PF2 everywhere, the collision logic
				 * only on the 1-bits (AHRM 6.8). */
				cPlayfields = 0x04;
				cLuminanceBits = cCode & 0x03;
			}
			else
			{
				cPlayfields = (u8)(0x01 << (cCode & 0x03));
			}
		}
		break;

	case GTIA_MODE_LUMINANCES:
		cBackground |= cPixel;
		cFifthPlayer |= cPixel;
		break;

	case GTIA_MODE_HUES:
		/* Pixel 0 always has luminance 0. */
		cBackground = cPixel ? (u8)(cBackground | (cPixel << 4)) : cBackground & 0xf0;
		cFifthPlayer = cPixel ? (u8)(cFifthPlayer | (cPixel << 4)) : cFifthPlayer & 0xf0;
		break;

	default:
		if((cPixel & 0x04) && !bMuted)
		{
			cPlayfields = (u8)(0x01 << (cPixel & 0x03));
		}
		break;
	}

	if(cObjects)
	{
		Gtia_LatchCollisions(pContext, cObjects,
							 cGtiaMode == 0 && pIoData->tGtiaOutput.bHires && !cLuminanceBits ? 0 : cPlayfields);
	}

	/* Mode 10 codes 0-3 act like players 0-3, but do not collide (AHRM 6.9). */
	if(cGtiaMode == GTIA_MODE_COLORS && cPixel < 4)
	{
		cPlayers |= (u8)(0x01 << cPixel);
	}

	/* Missiles count as their players, or as PF3 with the fifth player. */
	if(!(cPrior & 0x10))
	{
		cPlayers |= cMissiles;
	}
	else if(cMissiles)
	{
		cPlayfields |= 0x08;
	}

	sSelect = Gtia_PrioritySelect(cPrior, cPlayers, cPlayfields);
	for(i = 0; i < 4; i++)
	{
		if(sSelect & (0x10 << i))
		{
			cColor |= SRAM[IO_COLPM0_TRIG2 + i];
		}
	}
	if(sSelect & 0x01)
		cColor |= SRAM[IO_COLPF0];
	if(sSelect & 0x02)
		cColor |= SRAM[IO_COLPF1];
	if(sSelect & 0x04)
		cColor |= SRAM[IO_COLPF2];
	if(sSelect & 0x08)
		cColor |= cFifthPlayer;
	if(sSelect & PRIORITY_SELECT_BAK)
		cColor |= cBackground;

	/* The PF1 luminance lands on the 1-bits on top of anything (AHRM 6.8). */
	pDestination[0] = (cLuminanceBits & 0x02) ? (cColor & 0xf0) | (SRAM[IO_COLPF1] & 0x0f) : cColor;
	pDestination[1] = (cLuminanceBits & 0x01) ? (cColor & 0xf0) | (SRAM[IO_COLPF1] & 0x0f) : cColor;
}

void Gtia_DrawCycle(_6502_Context_t *pContext, u32 lCycle)
{
	IoData_t *pIoData = (IoData_t *)pContext->pIoData;
	GtiaOutput_t *pGtia = &pIoData->tGtiaOutput;
	const u8 *pCodes = pIoData->tDrawLineData.aAnCodes; /* color clocks 2w - 2 to 2w + 1 */
	u8 cPrior = SRAM[IO_PRIOR];
	u8 cFirstMode = pGtia->aPriorHistory[1] >> 6;
	u8 cSecondMode = pGtia->aPriorHistory[0] >> 6;
	u8 bVisibleLine = pIoData->tVideoData.lCurrentDisplayLine >= FIRST_VISIBLE_LINE &&
					  pIoData->tVideoData.lCurrentDisplayLine <= LAST_VISIBLE_LINE;
	u32 lClock = 2 * lCycle;

	/* Mode 10 turns on one color clock early (AHRM 6.10). */
	if(cFirstMode == 0 && cSecondMode == GTIA_MODE_COLORS)
	{
		cFirstMode = cSecondMode;
	}

	/* ANTIC announces hires lines during horizontal blank; any GTIA mode
	 * ends hires until the next line (AHRM 6.8). */
	if(lClock < FIRST_VISIBLE_CLOCK)
	{
		pGtia->bHires = Antic_IsHiresMode(pIoData->cCurrentDisplayListCommand);
	}
	if(cFirstMode)
	{
		pGtia->bHires = 0;
	}

	/* The GTIA modes pair color clocks by their position, whatever ANTIC's
	 * scroll offset is. Mode 10 lags by one color clock (AHRM 6.9). */
	if(bVisibleLine && lClock > FIRST_VISIBLE_CLOCK && lClock - 1 <= LAST_VISIBLE_CLOCK)
	{
		Gtia_DrawColorClock(pContext, lClock - 1, pGtia->aPriorHistory[0], cFirstMode, pCodes[1],
							(u8)(((pCodes[0] & 0x03) << 2) | (pCodes[1] & 0x03)), !(pCodes[1] & 0x04),
							pGtia->aObjects[0]);
	}
	if(cSecondMode)
	{
		pGtia->bHires = 0;
	}
	if(bVisibleLine && lClock >= FIRST_VISIBLE_CLOCK && lClock <= LAST_VISIBLE_CLOCK)
	{
		const u8 *pPair = cSecondMode == GTIA_MODE_COLORS ? pCodes : pCodes + 2;

		Gtia_DrawColorClock(pContext, lClock, cPrior, cSecondMode, pCodes[2],
							(u8)(((pPair[0] & 0x03) << 2) | (pPair[1] & 0x03)), !(pPair[1] & 0x04),
							pGtia->aObjects[1]);
	}

	pGtia->aPriorHistory[1] = pGtia->aPriorHistory[0];
	pGtia->aPriorHistory[0] = cPrior;

	/* The objects run through blanking, too (AHRM 6.5). */
	pGtia->aObjects[0] = Gtia_StepObjects(pContext, (lClock + 1) % COLOR_CLOCKS_PER_LINE);
	pGtia->aObjects[1] = Gtia_StepObjects(pContext, (lClock + 2) % COLOR_CLOCKS_PER_LINE);
	memcpy(pGtia->aPositionsAndSizes, &SRAM[IO_HPOSP0_M0PF], sizeof(pGtia->aPositionsAndSizes));
}
