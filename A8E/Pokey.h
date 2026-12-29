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
********************************************************************/

#ifndef _POKEY_H_
#define _POKEY_H_

#include "6502.h"

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

/* $D200 - $D2FF (POKEY) */
#define IO_AUDF1_POT0 0xd200
#define IO_AUDC1_POT1 0xd201
#define IO_AUDF2_POT2 0xd202
#define IO_AUDC2_POT3 0xd203
#define IO_AUDF3_POT4 0xd204
#define IO_AUDC3_POT5 0xd205
#define IO_AUDF4_POT6 0xd206
#define IO_AUDC4_POT7 0xd207
#define IO_AUDCTL_ALLPOT 0xd208
#define IO_STIMER_KBCODE 0xd209
#define IO_SKREST_RANDOM 0xd20a
#define IO_POTGO 0xd20b
#define IO_SEROUT_SERIN 0xd20d
#define IO_IRQEN_IRQST 0xd20e
#define IO_SKCTL_SKSTAT 0xd20f

u8 *Pokey_AUDF1_POT0(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDC1_POT1(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDF2_POT2(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDC2_POT3(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDF3_POT4(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDC3_POT5(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDF4_POT6(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDC4_POT7(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_AUDCTL_ALLPOT(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_STIMER_KBCODE(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_SKREST_RANDOM(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_POTGO(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_SEROUT_SERIN(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_IRQEN_IRQST(_6502_Context_t *pContext, u8 *pValue);
u8 *Pokey_SKCTL_SKSTAT(_6502_Context_t *pContext, u8 *pValue);

/* POKEY IRQs (AHRM 5.7, 14.4): IRQST bits are active low. A source latches its
   bit only while enabled in IRQEN, and the IRQ line stays asserted while any
   enabled bit is pending. Bit 3 is not latched; it shows the idle serial
   output shift register. */
void Pokey_UpdateIrqLine(_6502_Context_t *pContext);
void Pokey_RaiseIrq(_6502_Context_t *pContext, u8 cMask);
void Pokey_SetSerialOutputIdle(_6502_Context_t *pContext, u8 bIdle);

/* Delivers the SIO response bytes that have arrived into SERIN, raising the
   serial input IRQ for each; runs on the serial input event (AHRM 5.6). */
void Pokey_SerialInputSync(_6502_Context_t *pContext);

/* PIA CB2 drives the SIO command line (AHRM 9.1). */
void Pokey_SioCommandLine(_6502_Context_t *pContext, u8 bAsserted);

/* Keys as they close and open contacts in the key matrix; bits 6 and 7 of the
   key code are the Shift and Control state (AHRM 5.8). */
void Pokey_KeyDown(_6502_Context_t *pContext, u8 cKeyCode);
void Pokey_KeyUp(_6502_Context_t *pContext, u8 cKeyCode);
void Pokey_ShiftKey(_6502_Context_t *pContext, u8 bDown);
void Pokey_BreakKey(_6502_Context_t *pContext);

void Pokey_Init(_6502_Context_t *pContext);
void Pokey_Close(_6502_Context_t *pContext);
void Pokey_Sync(_6502_Context_t *pContext, u64 llCycle);

void Pokey_PotStartScan(_6502_Context_t *pContext);
void Pokey_PotUpdate(_6502_Context_t *pContext);

/* Returns 1 if audio buffer is too full and emulation should wait, 0 otherwise. */
int Pokey_ShouldThrottle(_6502_Context_t *pContext);

#endif
