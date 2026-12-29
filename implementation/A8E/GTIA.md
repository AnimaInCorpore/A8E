# GTIA

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/Gtia.c`, `A8E/Gtia.h`, `A8E/AtariIo.c` (palette, player/missile DMA), `A8E/tests/antic_graphics_modes_probe.c`, `A8E/tests/system_probe.c`
- Purpose: turn ANTIC's ANx codes and the player/missile graphics into colors, collisions and the console lines.
- Status: verified on 2026-12-29 (`implemented`).
- Model: timing and the known deviations are described once for both cores in the [hardware model](../HARDWARE_MODEL.md#gtia).
- Notes:
  - `Gtia_DrawCycle` draws two color clocks per machine cycle. `Gtia_StepObjects` runs the objects, `Gtia_LatchCollisions` the collisions and `Gtia_DrawColorClock` picks the color through `Gtia_PrioritySelect`.
  - `GtiaOutput_t` keeps what delays a register write: the last two PRIOR values, the positions and sizes of the last cycle, and the objects of the next two color clocks.
  - The line buffer has 456 pixels, two per color clock, so color clock `$30` is `x = 96`. The window shows `x = 88` to `423`.
  - `$D014` reads `$01` on PAL and `$0F` on NTSC (AHRM 6.1). `AtariIo_CreatePalette` builds the palette; NTSC follows AHRM D.2.
  - `Gtia_CONSOL` answers the OS ROM's check at `$C49A` from `m_cConsolHack`, which holds OPTION down unless BASIC is wanted (`-b`).
- Issues: see [known deviations](../HARDWARE_MODEL.md#known-deviations).
- Todo: none.
