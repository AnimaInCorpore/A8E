# POKEY

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `A8E/Pokey.c`, `A8E/Pokey.h`, `A8E/tests/system_probe.c`, `A8E/tests/pokey_pot_scan_probe.c`
- Purpose: sound, timers, random numbers, keyboard, paddles, serial port and the emulated disk drive.
- Status: verified on 2026-12-29 (`implemented`).
- Model: timers, clocks, serial port, output filters and the known deviations are described once for both cores in the [hardware model](../HARDWARE_MODEL.md#pokey).
- Notes:
  - `Pokey_Sync` brings the timers and the audio up to a cycle. Call it before a register write changes what they do from there on. Registers are read from `SRAM`, never copied.
  - `llPokeyTimerCycle` is the next underflow with an enabled timer IRQ; only then does the machine stop for POKEY.
  - The audio works without an SDL device, too: RANDOM and the timers do not depend on it.
  - `PokeyAudio_RingWrite` steers the buffer level by making samples up to 2 % longer or shorter, so the sound neither runs dry nor lags. `SDL_OpenAudio` is called without an obtained spec, so SDL converts to the device format.
  - `Pokey_KeyDown`, `Pokey_KeyUp`, `Pokey_ShiftKey` and `Pokey_BreakKey` are the key contacts; `aKeyMatrix` holds their state.
  - `Pokey_SerialInputSync` delivers the drive's bytes, `Pokey_SioCommandLine` frames its commands.
- Issues: see [known deviations](../HARDWARE_MODEL.md#known-deviations).
- Todo: compare the volume balance and the speaker level with recordings of a real machine.
