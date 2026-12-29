# PIA

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/Pia.c`, `A8E/Pia.h`, `A8E/tests/system_probe.c`, `A8E/tests/memory_expansion_probe.c`
- Purpose: joystick ports, memory banking and the SIO command line.
- Status: verified on 2026-12-29 (`partial`: no interrupts).
- Notes:
  - PACTL and PBCTL bit 2 choose between direction and output register. Both control registers read back bits 0-5 as written (AHRM 14.5).
  - Port A: ORA is in `SRAM[IO_PORTA]`, DDRA in `cValuePortA`, the joystick lines in `RAM[IO_PORTA]`. A read returns `input & (ORA | ~DDRA)`, so an output bit reads as the AND of ORA and the line (AHRM 2.5; Caverns of Mars needs it).
  - Port B: DDRB is in `cValuePortB`, ORB in `cOutputPortB`. `Pia_PortBPins` gives ORB on outputs and the pull-ups on inputs; that is what a read returns and what drives the memory map.
  - `Pia_ApplyPortB` maps the ROMs and the extended memory windows (AHRM 2.6, 2.7). BASIC needs bit 1 low, the self-test ROM bit 7 low and the OS ROM on. Expansions that reuse bits 1 and 7 for banks force both ROMs off while the CPU window is open.
  - `Pia_SwitchCpuWindow` swaps the selected 16K bank into `$4000-$7FFF`; `pAnticWindow` points ANTIC at its bank when its own window is open (bit 5 on 130XE and COMPY).
  - A PBCTL write that changes CB2 moves the SIO command line (`Pokey_SioCommandLine`, AHRM 9.1).
  - `Pia_Reset` clears every register, so port B reads the pull-ups: OS ROM in, everything else out (AHRM 2.4-2.6).
- Issues: the interrupt flags and the IRQ of CA1, CA2, CB1 and CB2 are missing; open inputs do not decay (AHRM 2.5).
- Todo: none.
