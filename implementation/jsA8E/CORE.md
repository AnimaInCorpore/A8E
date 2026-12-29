# Core Emulation

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `jsA8E/js/core/cpu.js`, `jsA8E/js/core/cpu_tables.js`, `jsA8E/js/core/antic.js`, `jsA8E/js/core/gtia.js`, `jsA8E/js/core/pokey.js`, `jsA8E/js/core/pokey_sio.js`, `jsA8E/js/core/memory.js`, `jsA8E/js/core/io.js`, `jsA8E/js/core/atari.js`, `jsA8E/js/core/hw.js`, `jsA8E/js/core/playfield/playfield.js`, `jsA8E/js/core/playfield/renderer_base.js`, `jsA8E/js/core/state.js`, `jsA8E/js/core/snapshot_codec.js`
- Purpose: mirror Atari hardware behavior in JavaScript with timing-compatible execution.
- Status: updated on 2026-09-22 (`partial`).

## Architecture

CPU/ANTIC/GTIA/POKEY execution is coordinated through shared machine state. `playfield/playfield.js` owns scanline orchestration, scratch-buffer setup, and active-line geometry. `playfield/renderer_base.js` owns `clockAction`, the DMA scheduler, CHBASE timing, PM interleave, and shared blank-line/background helpers. Per-mode pixel generators live in `playfield/mode_2_3.js`, `mode_4_5.js`, `mode_6_7.js`, and `mode_8_f.js`.

I/O decoding follows AHRM 2.3/2.5/4.1/5.1/6.1: `hw.ioRegisterAddress` folds an address onto its canonical register (GTIA every `$20` bytes, POKEY and ANTIC every `$10`, PIA every 4), `installIoHandlers` installs `ioAccess` at every mirror, and `ioAccess` dispatches on the canonical address. Every other `$D000-$D7FF` address, including unassigned ANTIC/POKEY slots, reads `$FF` (pulled-up XL bus); write-only GTIA slots `$D015-$D01E` read `$0F`, and NMIST bits 4-0 read 1.

State is created up-front by `state.js` into a fixed `ioData` shape. ANTIC and the playfield renderer rely on this fixed shape — `nmiTiming`, `chbaseTiming`, and per-line DMA buffers are never rebuilt lazily in hot paths. Media state is normalized through `getMediaState()` before reset/mount/snapshot work.

## Clock Domains

`io.clock` is the display beam clock (color clocks); `ctx.cycleCounter` is the CPU cycle counter. DLI deadlines use `io.clock`; timer/SIO deadlines use `cycleCounter`. The scheduler tracks separate beam/master wake thresholds (`ioBeamTimedEventCycle` / `ioMasterTimedEventCycle`) so scanline rendering and CPU execution each poll the correct domain. During `drawLine`, `io.clock` is the authoritative reference for all timed events.

## ANTIC / Display List

- NMIST DLI/VBI bits are set at cycle 7 of the triggering scanline; NMI is asserted at cycle 8 (AHRM 4.8). `DLI_HORIZONTAL_OFFSET = 7` marks the NMIST cycle; the event handler fires at cycle 7 to latch NMIST and again at cycle 8 to fire the NMI. The NMI handler begins at the first instruction boundary at cycle 10 or later.
- Same-scanline `NMIEN` writes: cycle-7 write enables the current DLI (with one-beam-cycle delay — NMI fires at cycle 9 instead of 8); cycle-8 write can still suppress the NMI; NMIST latches unconditionally at cycle 7 regardless of NMIEN.
- The VBI uses the same two-phase model on scan line 248: `io.vbiCycle` is armed at cycle 7 (NMIST VBI latches there and clears the DLI bit), the NMI fires at cycle 8, and the `NMIEN` cycle-7/8 gating (cycle-7 enable delays the NMI by one cycle, cycle-8 disable suppresses it) applies exactly as for DLIs.
- Vertical scrolling follows a live 4-bit row (delta) counter (`io.modeLineRowCounter`, AHRM 4.7). Region entry latches VSCROL as the start row at the mode-line fetch (deadline cycle 0) and wraps out-of-range values (GTIA 9++). The region-exit line ends when the counter matches the live VSCROL value, latched at the top of the cycle-109 clock action (writes through cycle 108 count); `evaluateModeLineEnd` advances the counter or schedules the next display-list fetch after each drawn scanline. Exit-line DLIs are armed dynamically at cycle 6 of the scanline whose counter matches VSCROL as of cycle 5, so the height decision and DLI decision can diverge (the AHRM "turbo" double-write trick). Character renderers derive glyph rows from the row counter with the AHRM 4.7 tall-line mappings (modes 2/3: rows 10-15 repeat 2-7, rows 8-9 blank/descend; modes 4/6: rows 8-15 repeat 0-7; modes 5/7: scanline counter halved).
- VCOUNT flips to the next scanline on cycle 111 of the previous line (AHRM 4.10), including the one-cycle PAL end-of-frame anomaly (`$9C` on the last scanline's cycle 111 before wrapping to `$00`).
- WSYNC stalls the CPU to cycle 105 (`WSYNC_CYCLE`); writes ≤ cycle 103 target the current line, writes ≥ cycle 104 (`WSYNC_BOUNDARY`) target the next line (AHRM 4.9).
- JVB decode ignores DLI/VSCROL bits; JVB+DLI replay re-arms one DLI per scanline until VBL. NMIST DLI bit follows AHRM lifetime (cleared at line 248 or NMIRES, not every scanline).
- ANTIC display list command bits are named constants: `ANTIC_DLI_BIT`, `ANTIC_LMS_BIT`, `ANTIC_MODE_BITS`, `ANTIC_JUMP_INSTRUCTION`, `ANTIC_JVB_INSTRUCTION`, etc.

## Playfield DMA and Active-Line Geometry

Active-line geometry maps GTIA horizontal positions from AHRM 6.2 into the 456-pixel line buffer: narrow starts at color clock `$40` (`x=128`), normal at `$30` (`x=96`), and wide at `$20` (`x=64`, with the normal viewport clipping the far-left wide area). HSCROL-promoted windows delay those baselines by one cycle per two color clocks of scroll.

DMA steal positions (AHRM 4.14): refresh at cycles 25/29/33/37/41/45/49/53/57 (one-cycle deferral; further blocked refreshes drop); display list instruction at cycle 1; LMS/jump address at cycles 6–7; missile DMA at cycle 0; player DMA at cycles 2–5 (AHRM 4.13).

Playfield DMA is scheduled per line cycle (`scheduledPlayfieldDma` array in `drawLine` state), not charged as a bulk stall. First-row display/name fetches fill a reusable 48-byte line buffer; repeated scanlines reuse buffered bytes. Character modes 2–7 place the character-data fetch in the `+3` cycle slot after the display/name fetch. Late fetches after cycle 105 use the virtual CPU bus path: the active CPU bus address is sampled even when it is `$0000` (JavaScript truthiness is not used as a validity check), and deferred-refresh overlaps read the undriven bus (AHRM 4.14), which the XL's data-bus pull-ups turn into `$FF` (AHRM 2.3).

Mapped bitmap modes consume bytes MSB-first per AHRM 4.5. Mode 8 repeats each two-bit color index across two output cycles (8 hires pixels), while mode A advances through all four two-bit pairs in the byte across four output cycles (4 hires pixels per color index).

## Character Modes (ANTIC 2–7)

- **CHBASE** (`$D409`): delayed latch in `currentCharacterBaseRegister()` (`renderer_base.js`). Per AHRM 4.4, the new value takes effect 2 color clocks after the bus write. Since the emulator executes instructions atomically (`executeOne`), the IO handler offsets by `(ctx.currentInstructionCycles − 1)` to account for the 6502 performing the write on the last cycle of the instruction (e.g., STA absolute writes on cycle 4, so the latch is placed at `io.clock + 3 + 2 = io.clock + 5`). The active value is used by all character renderers; `io.chbaseTiming` carries `rawValue`, `activeValue`, `pendingValue`, and `pendingClock`.
- **CHACTL** (`$D401`): latched once at scanline start in all text modes (2/3/4/5/6/7). A DLI write to CHACTL only affects the next scanline, not the remainder of the current one.
- Modes 4/5 use a 1K-aligned CHBASE mask (`& 0xfc00`); modes 6/7 use a 512-byte mask (`& 0xfe00`).
- Modes 5 and 7 always steal character-data DMA on every scanline (doubled lines are not a special case).
- Mode F only steals bitmap DMA on the first scanline of a stretched line.
- Vertical reflection (CHACTL bit 2) is applied in all modes 2–7.
- Modes 2/3: bit 7 of the character name is decoded via `decodeTextModeCharacter` using CHACTL bits 0 (blank) and 1 (invert); blanking forces zero glyph data and can still be inverted when both bits are set. Mode 4/5: bit 7 selects the alternate color set (PF3 substitution) directly without routing through `decodeTextModeCharacter`, matching real hardware. Modes 6/7: upper two bits of the character name select the foreground color index; the remaining 6 bits are the character code.

## Player-Missile Graphics

PMG DMA fetches happen in `fetchPmgDmaCycle` (in `gtia.js`, called from `clockAction`): missile at lineCycle 0, players 0–3 at lineCycles 2–5. `VDELAY` masks per-sprite fetches on even scan lines (holds the previous latch); it does not shift PMG memory rows. Player DMA keeps the missile slot active regardless (AHRM 4.13).

`PMBASE` is read live at each DMA cycle. This means a DLI write to PMBASE between cycles 5 and 0 of adjacent scanlines applies cleanly; a write during cycles 0–5 of an active scanline will cause a mixed-base fetch for that scanline (missiles use old base, late players use new base). This matches real hardware behavior.

PM graphics are drawn interleaved with playfield pixels via `drawPlayerMissilesClock` called from `clockAction` during `drawLine`. Each color clock with an active player or missile is colored by `resolvePriorityClock` from the AHRM 6.7 equations (`prioritySelect`): missiles join their players (or PF3 with the fifth player), GTIA mode 10 codes 0-3 (`PRIO_M10_PMn`) count as players, and the selected color registers are ORed ($00 when nothing is selected; the background keeps the rendered pixel). In hires modes the logic sees PF2 and the PF1 luminance lands on the 1-bits afterwards (AHRM 6.8). Collisions still use the raw signals; the old non-interleaved path (lines 0-7 only) keeps the mask priorities. Priority compositing uses a `Uint16Array` priority buffer; all player/missile draw functions mask with `& 0xffff`. Priority constants `PRIO_PF3` and `PRIO_M10_PM0-3` are wired through the full config chain (`atari.js → antic.js → A8EPlayfield → A8EPlayfieldRenderer → renderer_base → mode_*.js`). The interleaved GTIA path now models PM output with a per-line shift-register/state-machine pair per object: a trigger ORs in fresh latch data, resets the size state, and lets mid-image rightward retriggers build overlapping images without moving the already-started copy. PM horizontal origin uses the same AHRM 6.2 coordinate mapping as playfield rendering, so HPOS `$30` lands on the normal playfield left edge (`x=96` in the full 456-pixel line buffer). HSCROL-clipped lines preserve already-composited PMG pixels in both the aperture fill and the trailing border fill.

## POKEY / Pot Scan

Pot scans track an accumulated counter rather than a fixed 28-cycle divider. Slow scans advance once per scanline; fast scans advance once per machine cycle and can expose the `229` terminal count (held for one extra cycle before forcing `ALLPOT` low). Scans run through the terminal hold cycle even after `ALLPOT` has cleared. `SKCTL` mode changes resync the active scan counter from the current cycle. JS snapshots preserve mid-scan state (`lastCycle`, `terminalCycle`, current count).

IRQs follow AHRM 5.7/14.4 (`io.js`): IRQST is active low and `raisePokeyIrq` latches a source's bit only while its IRQEN bit is set, so events of disabled sources are lost; an IRQEN write resets the disabled bits. Bit 3 is not latched: `setSerialOutputIdle` shows the serial output state (0 = idle, so IRQST reads `$F7` at rest; a SEROUT write sets it busy) and IRQEN writes leave it alone. `updateIrqLine` sets `ctx.irqPending` as a level (`~IRQST & IRQEN`); the CPU takes the IRQ while it is set and I is clear without consuming it, so no stale IRQs remain after the source is acknowledged. Reading SERIN has no IRQ side effect. Snapshot import recomputes the line from IRQST/IRQEN.

## PIA

`io.js` keeps ORA in `sram[IO_PORTA]`, DDRA in `io.valuePortA`, and the joystick input in `ram[IO_PORTA]`. `piaPortARead` returns `input & (ORA | ~DDRA)`, so port A output bits read as the AND of ORA and the external line (AHRM 2.5). ORA powers on as `$00` (AHRM 14.5). PACTL/PBCTL read back bits 0-5 as written. Port B keeps DDRB in `io.valuePortB` and ORB in `io.outputPortB`; `piaPortBPins` gives ORB on outputs and the `$FF` pull-ups on inputs, and `piaPortBWrite` maps the ROMs and the extended memory windows for those pins (AHRM 2.5-2.7). PIA interrupt flags are not modeled.

## Video Standard and Extended Memory

`hw.js` reads `A8E_BOOT_OPTIONS.videoStandard` when the scripts load and exports `VIDEO_STANDARD`, `LINES_PER_SCREEN` (312 or 262) and `ATARI_CPU_HZ`; NTSC also selects the AHRM D.2 palette and `$D014` = `$0F`, and VCOUNT keeps the cycle-111 end-of-frame anomaly on both standards (AHRM 4.10). `io.js` defines `EXTENDED_MEMORY_PROFILES` (AHRM 2.7 Table 1): `switchCpuWindow` swaps the selected bank into `ram[$4000-$7FFF]`, and `anticRead` serves ANTIC fetches from `anticWindow` when ANTIC has its own bank (130XE/COMPY bit 5). `memory.hardReset` creates the banks for `machine.memoryExpansion`, and snapshots carry `outputPortB` plus the banks.

## Reset

The F5 key runs `io.warmReset`, the XL Reset key (AHRM 2.4): NMIEN, DMACTL and the NMIEN timing latches clear (AHRM 4.1), the PIA registers clear and `piaPortBWrite(ctx, 0xff)` applies the port B pull-ups (OS ROM in, BASIC and self-test out, RAM under the ROMs kept; AHRM 2.5, 2.6), then the CPU fetches the OS reset vector. RAM is kept, so the OS warm-starts. The UI/automation reset (`memory.hardReset`) is a power cycle: it clears `ram`/`sram` before re-initializing the chips, so the OS always cold-starts and boots the mounted media. TRIG3 is the cartridge sense line and reads 0 (`trigPhysical[3] = 0`, AHRM 2.8); `releaseAll` leaves it alone.

## CPU

All documented and undocumented opcodes are implemented, including the fake6502/Lorenz suite: `ANE`, `LXA`, `ARR`, `LAS`, `SHA`, `SHX`, `SHY`, `TAS`, `RRA`, `SBX`, with the `SHX`/`SHY` write-address glitch. `$EB` is an alias of `SBC #imm`. The 12 KIL/JAM opcodes set `ctx.halted`: `executeOne`/`run` only advance the clock (timed I/O events keep running), NMI/IRQ are ignored, and only `reset()` clears it (AHRM 3.5). The automation illegal-opcode hook still reports KIL opcodes. Decimal mode follows the NMOS 6502 (AHRM 3.2): `ADC` takes N/V from the intermediate sum and Z from the binary sum, `SBC` flags are binary, and no extra decimal cycle is charged.

## Snapshots

Snapshot saves default to advancing paused execution to the next frame boundary before encoding, avoiding unstable mid-frame raster state (`timing: "exact"` opts out). Payloads capture CPU registers/counters (including the KIL `halted` flag), RAM + shadow RAM, video buffers, `ioData` timing/custom-chip state (including `nmiTiming`, `chbaseTiming`, `vbiCycle`, the ANTIC mode-line row-counter state, POKEY pot-scan state, ANTIC timing latch), mounted media/ROM bytes, debugger trace/breakpoints, input bookkeeping, and H: device HostFS file set plus open-channel state. Snapshots predating `vbiCycle`/row-counter fields restore with quiescent defaults (safe for the default frame-boundary saves). `setupMemoryMap` only maps ROMs over RAM; it no longer copies the shadow memory back into RAM, which lost RAM under banked-out ROMs on restore.

## XEX Preflight

XEX mount preflight simulates the file's writes in load order, so a segment that writes `D301` can bank ROM out before later bytes target extended address ranges. Writes that are still ROM-backed at the time they execute are rejected. The default reset `PORTB` value is `DEFAULT_PORTB` (`$FD`, as the XL OS leaves it after booting with BASIC) and inherits the `Option-on-Start` policy when no explicit override is supplied.

## Issues
- Broader real-content raster verification (chained DLIs, PMG priority ladders, wide-playfield artifacts) is still incomplete.
- The AHRM 4.8 missed-NMI case (an IRQ acknowledged at exactly cycle 4 swallowing the cycle-8 NMI) is not modeled.
- Blanked extended text rows (modes 2/3 rows 8-9 for non-descender characters) skip the character-data bus fetch instead of fetching and discarding, so their DMA steal timing is approximated.
- The interleaved PMG path still reconstructs the hidden part of a scanline from current register state at the first visible span, rather than replaying every earlier same-line write cycle by cycle.
- The open items from the 2026-11-17 AHRM audit apply to both cores and are listed once in the native notes: CPU bus-access and interrupt timing ([CPU](../A8E/CPU.md)), ANTIC display-list DMA, mid-line DMACTL/HSCROL and PENH/PENV ([ANTIC](../A8E/ANTIC.md)), GTIA display lag, CONSOL speaker and GTIA-mode details ([GTIA](../A8E/GTIA.md)), and POKEY serial/keyboard/audio details plus SIO framing and drive timing ([POKEY](../A8E/POKEY.md)).

## Todo
- Finish the raster-content sweep, including the AHRM VSCROL corner-case examples (Atomix Plus!, GTIA 9++ content).
