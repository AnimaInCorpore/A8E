# CPU (6502)

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/6502.c`, `A8E/6502.h`, `A8E/tests/cpu_probe.c`, `A8E/tests/antic_timing_probe.c`, `A8E/tests/antic_dma_probe.c`
- Purpose: execute 6502 instructions on their real bus cycles.
- Status: verified on 2026-12-29 (`implemented`).
- Model: timing, interrupts, WSYNC and the known deviations are described once for both cores in the [hardware model](../HARDWARE_MODEL.md#cpu).
- Notes:
  - `_6502_Clock(ctx, cycle, dma)` runs one bus cycle. The first cycle of an instruction decodes it and adds its length to `llCycleCounter`; the last one executes it. A cycle that ANTIC takes only moves `llCycleCounter` on.
  - `_6502_Nmi` sets the edge latch `cNmiPendingFlag`. `cIrqPendingFlag` is the level of the IRQ line, which `Pokey_UpdateIrqLine` drives. `_6502_Clock` latches both at the end of every cycle, and instructions poll the latched values.
  - `llHaltStartCycle` and `llHaltEndCycle` are the WSYNC window; `Antic_WSYNC` sets them.
  - `_6502_BusByte` gives the byte on the CPU's bus for ANTIC and GTIA fetches without DMA. `_6502_Read` reads an address the way the CPU does.
  - `_6502_Run` runs until a cycle. The event function draws whole scan lines and clocks the CPU with them, so one call can run many instructions. `_6502_Execute` runs one instruction without the beam and is only used outside a line and by the probes.
  - The access functions of I/O addresses get `NULL` for a read and a pointer to the value for a write.
- Issues: see [known deviations](../HARDWARE_MODEL.md#known-deviations).
- Todo: none.
