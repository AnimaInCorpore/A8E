# ANTIC

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/Antic.c`, `A8E/Antic.h`, `A8E/AtariIo.c`, `A8E/AtariIo.h`, `A8E/tests/antic_timing_probe.c`, `A8E/tests/antic_dma_probe.c`, `A8E/tests/antic_graphics_modes_probe.c`
- Purpose: display list, DMA, playfield pixels and NMIs.
- Status: verified on 2026-12-29 (`implemented`).
- Model: timing and the known deviations are described once for both cores in the [hardware model](../HARDWARE_MODEL.md#antic).
- Notes:
  - `Antic.c` holds the registers, the playfield DMA (`Antic_PlayfieldDma`) and the shift register (`Antic_ShiftPlayfield`). `g_aAnticModeInfo` describes the 16 modes.
  - `AtariIo.c` holds the beam: `AtariIo_DrawClockAction` runs one machine cycle, `AtariIo_RunDmaCycle` its DMA, `AtariIoFetchLine` the display list step, `AtariIoEvaluateModeLineEnd` the row counter and `AtariIo_CycleTimedEvent` the DLI and VBI.
  - `DrawLineData_t` is the state of the current line: DMA clock, line buffer, the queues between fetch and shift register, shift clock and the last four ANx codes. The DMA clock and `cPmgDmactl` live on into the next line.
  - `Antic_Read` is every ANTIC memory fetch. It honors the separate ANTIC window of extended memory and asks the chips for `$D000-$D7FF`.
- Issues: see [known deviations](../HARDWARE_MODEL.md#known-deviations).
- Todo: watch titles with unusual DLI and scrolling code during the [content sweep](../../legacy/COLOR_CLOCK_ACCURACY.md), such as Atomix Plus! and GTIA 9++ demos.
