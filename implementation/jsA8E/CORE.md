# Core Emulation

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `jsA8E/js/core/{cpu,cpu_tables,antic,playfield,gtia,pokey,pokey_sio,io,memory,state,hw,atari,atari_support,atari_snapshot,snapshot_codec}.js`
- Purpose: the Atari 800 XL itself.
- Status: verified on 2026-12-29 (`implemented`).
- Model: timing, accuracy and the known deviations are described once for both cores in the [hardware model](../HARDWARE_MODEL.md). This file only describes how the JavaScript code is built.

## Architecture

- `hw.js` holds the constants. It reads `A8E_BOOT_OPTIONS.videoStandard` when it loads and exports `VIDEO_STANDARD`, `LINES_PER_SCREEN` and `ATARI_CPU_HZ`.
- `state.js` creates the whole machine state (`ioData`) in one fixed shape, so the hot paths never create fields. `currentCycle(ctx)` is the cycle of the current register access or event.
- `cpu.js` runs one bus cycle per `clock()` call; `run()` runs until a cycle and lets due events draw whole scan lines.
- `antic.js` holds the beam: `clockAction` runs one machine cycle, `ioCycleTimedEvent` the due events, `fetchLine` the display list and `evaluateModeLineEnd` the row counter.
- `playfield.js` is ANTIC's playfield DMA and shift register for all modes; `MODE_INFO` describes them.
- `gtia.js` turns ANx codes and objects into palette indexes in `video.pixels`, 456 per line. Color clock `$30` is `x = 96`; the view starts at `x = 88` and is 336 wide.
- `io.js` decodes the registers, the PIA and the extended memory. `hw.ioRegisterAddress` folds a mirror address onto its register.
- `pokey.js` holds timers, noise, keyboard, paddles and audio, `pokey_sio.js` the serial port and the disk drive.
- `memory.js` maps the ROMs, mounts media, resets the machine and saves its state. `atari.js` is the public app and the frame loop.
- Load order is set in three places that must agree: `index.html`, `headless.js` and `emulator_worker.js`.

## Cycle Counters

`io.clock` is the beam clock, `ctx.cycleCounter` the end of the CPU's current instruction. Both keep growing as numbers. Never use `| 0` on them: they pass 2^31 after about 20 minutes.

## Memory

- `ctx.ram` is what the CPU reads. `ctx.sram` holds written register values and the RAM under a mapped ROM.
- `piaPortBPins` gives ORB on outputs and the pull-ups on inputs; `piaPortBWrite` maps ROMs and windows for them. `switchCpuWindow` swaps the selected bank into `$4000-$7FFF`, and `anticRead` reads ANTIC's own bank when that window is open (130XE, COMPY).
- `EXTENDED_MEMORY_PROFILES` in `io.js` lists the expansions (AHRM 2.7, Table 1).

## Reset

- F5 runs `io.warmReset`, the XL Reset key (AHRM 2.4). RAM stays, so the OS warm-starts.
- The Reset button and the automation reset run `memory.hardReset`, a power cycle: RAM is cleared and the mounted media boots.
- TRIG3 reads 0, no cartridge (AHRM 2.8); `releaseAll` leaves it alone.

## Snapshots

- A save first runs to the next frame unless `timing: "exact"` is set. An exact snapshot can lie inside an instruction; `exportExecutionState` keeps that part of the CPU.
- A snapshot holds CPU, RAM and banks, chip and beam state, POKEY's timers, video, media, ROMs, the debugger, input and the H: device.
- Older snapshots load. Fields they lack start empty, and POKEY's timers restart from the registers.
- `setupMemoryMap` only maps ROMs over RAM and never copies `sram` back into RAM.

## XEX Preflight

`memory.js` simulates the writes of a XEX in load order, so a segment that writes `$D301` can bank a ROM out for the next one. Writes that would hit a ROM are rejected. It starts from `DEFAULT_PORTB` (`$FD`, as the OS leaves it with BASIC) unless a reset option says otherwise.

## Issues

- See [known deviations](../HARDWARE_MODEL.md#known-deviations).

## Todo

- Finish the [content sweep](../../legacy/COLOR_CLOCK_ACCURACY.md).
