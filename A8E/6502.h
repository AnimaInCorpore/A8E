/********************************************************************
*
*
*
* 6502 Prozessor-Emulation
*
* (c) 2004 Sascha Springer
*
*
*
********************************************************************/

#ifndef _6502_H_
#define _6502_H_

/********************************************************************
*
*
* Definitionen
*
*
********************************************************************/

#define _6502_MEMORY_SIZE 0x10000

#define CPU pContext->tCpu
#define PS pContext->tCpu.ps
#define RAM pContext->pMemory
#define SRAM pContext->pShadowMemory
#define IO pContext->pIoMemory

typedef char s8;
typedef unsigned char u8;
typedef short s16;
typedef unsigned short u16;
typedef long s32;
typedef unsigned long u32;
typedef long long s64;
typedef unsigned long long u64;

typedef struct
{
	u8 n, v, b, d, i, z, c;
} _6502_Flags_t;

typedef struct
{
	u8 a;
	u8 x;
	u8 y;
	u8 sp;
	_6502_Flags_t ps;
	u16 pc;
} _6502_Register_t;

/* What the CPU is in the middle of. An instruction or interrupt sequence
 * begins on its first cycle and takes effect on its last one, where the 6502
 * does its register access. */
typedef enum
{
	CPU_PENDING_NONE,
	CPU_PENDING_INSTRUCTION,
	CPU_PENDING_INTERRUPT /* IRQ, NMI or BRK entry sequence */
} _6502_Pending_t;

typedef struct _6502_Context
{
	_6502_Register_t tCpu;
	u8 *pMemory;

	u8 *pShadowMemory;

	u8 *(**pAccessFunctionList)(struct _6502_Context *, u8 *);

	u8 *(*AccessFunction)(struct _6502_Context *, u8 *);
	u16 sAccessAddress;
	u8 cPageCrossed;

	_6502_Pending_t ePending;
	u8 cOpcode;
	u16 sNextPc;              /* PC after the operand bytes; PC to push for an interrupt */
	u8 cBranchTaken;
	u8 cInterruptPollCycle;   /* cycles left when the interrupts are polled */
	u16 sNextInterruptVector; /* interrupt accepted by the last poll, 0 if none */
	u16 sInterruptVector;
	u8 cInterruptBreakFlag;

	u64 llCycleCounter;  /* cycle after the pending instruction or stolen cycle */
	u64 llHaltStartCycle; /* cycles [start, end) with RDY pulled low by WSYNC */
	u64 llHaltEndCycle;

	u64 llIoCycleTimedEventCycle;
	u64 llIoMasterTimedEventCycle;
	u64 llIoBeamTimedEventCycle;
	void (*IoCycleTimedEventFunction)(struct _6502_Context *);

	u8 cNmiPendingFlag; /* NMI edge latch, set by _6502_Nmi, cleared when serviced (AHRM 3.4) */
	u8 cIrqPendingFlag; /* IRQ line level, driven by POKEY (AHRM 5.7) */
	u8 cNmiDetectedFlag; /* both inputs as they were in the previous bus cycle, */
	u8 cIrqDetectedFlag; /* which is what the CPU acts on */
	u8 cHaltedFlag; /* set by a KIL opcode; only a reset clears it */

	void *pIoData;
} _6502_Context_t;

void _6502_Init();
_6502_Context_t *_6502_Open();
void _6502_Close(_6502_Context_t *pContext);

void _6502_SetRom(_6502_Context_t *pContext, u16 sStart, u16 sEnd);
void _6502_SetRam(_6502_Context_t *pContext, u16 sStart, u16 sEnd);
void _6502_SetIo(_6502_Context_t *pContext, u16 sAddress, u8 *(*IoAccessFunction)(_6502_Context_t *, u8 *));

void _6502_Status(_6502_Context_t *pContext);
u16 _6502_Disassemble(_6502_Context_t *pContext, u16 sAddress);
u16 _6502_DisassembleLive(_6502_Context_t *pContext, u16 sAddress);

void _6502_Nmi(_6502_Context_t *pContext);
void _6502_Reset(_6502_Context_t *pContext);
void _6502_Clock(_6502_Context_t *pContext, u64 llCycle, u8 cDmaFlag);
u8 _6502_Read(_6502_Context_t *pContext, u16 sAddress);
u8 _6502_BusByte(_6502_Context_t *pContext, u64 llCycle);
void _6502_Execute(_6502_Context_t *pContext);
u64 _6502_Run(_6502_Context_t *pContext, u64 llCycles);

#endif
