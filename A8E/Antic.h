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
********************************************************************/

#ifndef _ANTIC_H_
#define _ANTIC_H_

#include "6502.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

#define NMI_DLI 0x80
#define NMI_VBI 0x40
#define NMI_RESET 0x20

/* $D400 - $D5FF (ANTIC) */
#define IO_DMACTL 0xd400
#define IO_CHACTL 0xd401
#define IO_DLISTL 0xd402
#define IO_DLISTH 0xd403
#define IO_HSCROL 0xd404
#define IO_VSCROL 0xd405
#define IO_PMBASE 0xd407
#define IO_CHBASE 0xd409
#define IO_WSYNC 0xd40a
#define IO_VCOUNT 0xd40b
#define IO_PENH 0xd40c
#define IO_PENV 0xd40d
#define IO_NMIEN 0xd40e
#define IO_NMIRES_NMIST 0xd40f

u8 *Antic_DMACTL(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_CHACTL(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_DLISTL(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_DLISTH(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_HSCROL(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_VSCROL(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_PMBASE(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_CHBASE(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_WSYNC(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_VCOUNT(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_PENH(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_PENV(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_NMIEN(_6502_Context_t *pContext, u8 *pValue);
u8 *Antic_NMIRES_NMIST(_6502_Context_t *pContext, u8 *pValue);

/* Playfield modes (AHRM 4.4, 4.5 and 4.12, Table 7) */
typedef struct
{
	u8 cRows; /* scan lines per mode line */
	u8 cCyclesPerByte; /* length of the DMA clock ring, 0: no playfield */
	u8 cShiftTaps; /* bits of the shift clock ring that shift */
	u8 cBitsPerPixel;
	u16 sCodes; /* ANx codes of the pixel values, one per nibble */
} AnticModeInfo_t;

extern const AnticModeInfo_t g_aAnticModeInfo[16];

u8 Antic_IsHiresMode(u8 cInstruction);
u8 Antic_Read(_6502_Context_t *pContext, u16 sAddress);
u8 Antic_ReadIdleBus(_6502_Context_t *pContext, u32 lCycle);
u8 Antic_PlayfieldDma(_6502_Context_t *pContext, u32 lCycle);
void Antic_ShiftPlayfield(_6502_Context_t *pContext, u32 lCycle);

#endif
