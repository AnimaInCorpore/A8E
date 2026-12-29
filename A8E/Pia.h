/********************************************************************
*
*
*
* PIA
*
* (c) 2004 Sascha Springer
*
*
*
********************************************************************/

#ifndef _PIA_H_
#define _PIA_H_

#include "6502.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

/* $D300 - $D3FF (PIA) */
#define IO_PORTA 0xd300
#define IO_PORTB 0xd301
#define IO_PACTL 0xd302
#define IO_PBCTL 0xd303

/* PBCTL bits 5-3 = 110 drive CB2, the SIO command line, low (AHRM 9.1). */
#define PIA_SIO_COMMAND(pbctl) (((pbctl) & 0x38) == 0x30)

u8 *Pia_PORTA(_6502_Context_t *pContext, u8 *pValue);
u8 *Pia_PORTB(_6502_Context_t *pContext, u8 *pValue);
u8 *Pia_PACTL(_6502_Context_t *pContext, u8 *pValue);
u8 *Pia_PBCTL(_6502_Context_t *pContext, u8 *pValue);

void Pia_Reset(_6502_Context_t *pContext);

#endif
