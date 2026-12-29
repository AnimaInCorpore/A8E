# Atari I/O and System Glue

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/AtariIo.c`, `A8E/AtariIo.h`, `A8E/A8E.c`, `A8E/tests/system_probe.c`
- Purpose: connect the chips, run the beam and the main loop, load ROMs and media, and read the host keyboard.
- Status: verified on 2026-12-29 (`implemented`).
- Model: the order of one machine cycle is in the [hardware model](../HARDWARE_MODEL.md#order-of-one-machine-cycle).
- Notes:
  - `AtariIo_CycleTimedEvent` draws a whole scan line when the CPU's counter reaches its start. Inside the line `AtariIo_DrawClockAction` clocks everything, and due events run in it.
  - `AtariIo_SetIoWithMirrors` installs each register handler at every mirror (AHRM 2.5, 4.1, 5.1, 6.1). `RAM[$D000-$D7FF]` starts with `$FF`, so open addresses read the pulled-up bus (AHRM 2.3).
  - `AtariIoKeyboardEvent` ignores SDL key repeats; POKEY has no repeat, the OS repeats while SKSTAT bit 2 is low (AHRM 5.8). Shift+arrow sends the Atari cursor keys `$8E/$8F/$86/$87`. F1, F6/Caps Lock, F7 and Esc map like in jsA8E.
  - F5 runs `AtariIoWarmReset`, the XL Reset key (AHRM 2.4). RAM stays, so the OS warm-starts.
  - TRIG3 reads 0, no cartridge (AHRM 2.8).
  - `AtariIoOpenMachine` takes the video standard and the memory expansion. NTSC sets 262 lines, the NTSC palette and `$D014`; `A8E.c` runs 1.79 MHz frames in a window 288 pixels wide (NTSC pixels are 0.857:1). `AtariIo_OpenExtendedMemory` allocates the banks for `-128K` to `-1088R`.
  - The XEX boot loader tests both bytes of RUNAD and INITAD, so entry points in zero page work.
- Issues: F12 disassembly cannot be stopped without a restart; see [Debug](DEBUG.md).
- Todo: none.
