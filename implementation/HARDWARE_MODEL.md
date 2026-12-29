# Hardware Model

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

What the emulation does, how exact it is, and where it still differs from an
Atari 800 XL. Both cores (`A8E/` in C, `jsA8E/` in JavaScript) implement this
one model with the same structure and nearly the same names. Change them
together, and update this file with them. The notes in `A8E/` and `jsA8E/` only
add what is specific to one port.

The machine is a PAL Atari 800 XL: 312 lines of 114 machine cycles at
1.773447 MHz. NTSC and extended memory are options.

## Order of One Machine Cycle

The machine runs cycle by cycle. For cycle `w` of a scan line:

1. The deadlines that belong to the cycle: exit-line DLI (6), end of a mode
   line in a scrolled region (109), VCOUNT (111).
2. ANTIC's DMA: player/missile, display list, playfield, then refresh. It
   returns whether ANTIC takes the bus.
3. ANTIC's shift register: ANx codes for color clocks `2w` and `2w + 1`.
4. Events that are due: NMI, POKEY timer IRQs, serial port.
5. One bus cycle of the CPU, unless ANTIC has the bus or WSYNC halts it.
6. GTIA's output of color clocks `2w - 1` and `2w`.

The beam clock counts every machine cycle and is the time base for ANTIC, GTIA,
POKEY and the serial port. The CPU's own cycle counter says when its current
instruction ends; every DMA or halt cycle moves it on by one.

| Step | `A8E/` | `jsA8E/js/core/` |
|------|--------|------------------|
| One machine cycle | `AtariIo_DrawClockAction` | `antic.js` `clockAction` |
| DMA of a cycle | `AtariIo_RunDmaCycle` | `antic.js` `runDmaCycle` |
| Display list step | `AtariIoFetchLine`, `AtariIo_StartModeLine` | `antic.js` `fetchLine`, `startModeLine` |
| Player/missile DMA | `AtariIo_FetchPmgDmaCycle` | `antic.js` `pmgDma` |
| Playfield DMA | `Antic_PlayfieldDma` | `playfield.js` `playfieldDma` |
| Playfield pixels | `Antic_ShiftPlayfield` | `playfield.js` `shiftPlayfield` |
| Memory as ANTIC sees it | `Antic_Read` | `io.js` `anticRead` |
| Idle bus | `Antic_ReadIdleBus`, `_6502_BusByte` | `playfield.js` `readIdleBus`, `cpu.js` `busByte` |
| Timed events | `AtariIo_CycleTimedEvent` | `antic.js` `ioCycleTimedEvent` |
| CPU bus cycle | `_6502_Clock` | `cpu.js` `clock` |
| GTIA output | `Gtia_DrawCycle` | `gtia.js` `drawCycle` |
| POKEY up to a cycle | `Pokey_Sync` | `pokey.js` `sync` |
| Current bus cycle | `AtariIoCurrentCycle` | `currentCycle` |

## CPU

- All documented and undocumented NMOS opcodes, with NMOS decimal mode. `$EB` is
  `SBC #imm`. The 12 KIL opcodes jam the CPU until reset (AHRM 3.2, 3.5).
- An instruction is decoded on its first bus cycle and executed on its last one,
  which is where the 6502 reads or writes its operand. So register writes, VCOUNT
  and RANDOM reads, and the NMIEN, VSCROL and WSYNC deadlines need no correction
  for instruction length (AHRM 3.3).
- Interrupts are polled on the second to last cycle, before the instruction
  changes P: `CLI`, `SEI` and `PLP` act one instruction late, `RTI` acts at once,
  and a taken branch within its page does not poll in its extra cycle (AHRM 3.4).
- The interrupt entry takes 7 cycles and does not poll, so the first handler
  instruction always runs. An NMI that arrives early enough takes over an IRQ or
  `BRK` entry; one that arrives as the vector is chosen is lost (AHRM 3.4, 4.8).
- The NMI is an edge latch and nests. The IRQ is a level that POKEY holds until
  the source is acknowledged.
- WSYNC halts the CPU from the second cycle after the write until cycle 105. The
  next instruction has fetched its opcode by then, so it seems to start on cycle
  104, later if DMA takes the cycle after the write. A write after cycle 103
  waits for the next line (AHRM 4.9).

## ANTIC

- **Display list** (AHRM 4.6): the instruction is fetched on cycle 1 and its
  address on cycles 6-7. Without display list DMA the last instruction repeats. A
  jump stretched by a scrolled region loads its target on every line.
- **Row counter** (AHRM 4.7): a live 4-bit counter sets the height of a mode line.
  VSCROL counts for the start of a region at the fetch, for its end through cycle
  108, and for the DLI of that line through cycle 5. The counter wraps, so GTIA
  9++ lines work.
- **NMIs** (AHRM 4.8): DLI and VBI (line 248) set NMIST on cycle 7 and raise the
  NMI on cycle 8. The CPU starts the entry on cycle 10 at the earliest and the
  handler on cycle 17. NMIEN enables through cycle 7 (one cycle late on 7) and
  can still block on cycle 8.
- **VCOUNT** changes on cycle 111 and shows `$9C` (PAL) or `$83` (NTSC) for one
  cycle at the end of the frame (AHRM 4.10).
- **Playfield DMA** (AHRM 4.11, 4.12): an 8-bit ring, the DMA clock, times the
  fetches. DMACTL and HSCROL only move its start and stop positions, so mid-line
  changes and abnormal DMA follow from the ring. The first line of a mode line
  fills the 48-byte line buffer; character data is fetched on every line. No DMA
  runs after cycle 105: such a fetch loads what the idle bus holds (AHRM 4.14).
- **Pixels**: a 4-bit ring, the shift clock, times the shift register. HSCROL bit
  0 delays the pixels by one color clock. DMACTL sets the display window at once.
- **CHBASE** takes effect two cycles after the write. CHACTL and the row counter
  are read when the character data is fetched (AHRM 4.4).
- **Refresh**: nine cycles from cycle 25 on, every four cycles. One blocked cycle
  can wait for a free one, further ones are dropped (AHRM 4.14).
- **Player/missile DMA** runs on lines 8-247: missiles on cycle 0, players on
  cycles 2-5. It sees a DMACTL write two cycles later (AHRM 4.13).

## GTIA

- Every color clock runs eight position comparators, shift registers and size
  state machines, also during blanking. A second match while an image is still
  shifted out merges both (AHRM 6.5).
- Register writes on cycle `w` show from these color clocks on (AHRM 6.10, Table
  18): colors `2w - 1`, PRIOR `2w`, graphics `2w + 1`, GTIA mode `2w + 2`,
  position and size `2w + 3`.
- The priority logic uses the AHRM 6.7 equations, including mixed colors and the
  black of conflicting priority bits. In hires modes it sees PF2, and the PF1
  luminance lands on the 1-bits afterwards (AHRM 6.8).
- GTIA modes work with every ANTIC mode. They pair color clocks by position, mode
  10 lags by one color clock and its codes 0-3 act as players (AHRM 6.9). Hires
  stays off for the rest of a line once a GTIA mode was on.
- Collisions register at color clocks `$22-$DD` on lines 8-247 (AHRM 6.6).
- With player loading on in GRACTL but player DMA off in DMACTL, the players load
  what the CPU has on the bus (AHRM 6.5).
- CONSOL reads each line low when its key is down or a 1 was written to it. Bit 3
  drives the speaker line into the audio output (AHRM 6.11, E.4).

## POKEY

- **Timers and audio are the same counters** (AHRM 5.3). For each channel the core
  keeps the cycle of the next underflow, so nothing runs per cycle. Periods at
  1.79 MHz are AUDF + 4 and AUDF + 7 for a linked pair; the high timer follows
  its low timer by three cycles. STIMER reloads three cycles after the write.
- **Clocks** (AHRM 5.2): the 64 and 15 kHz clocks pulse 19 + 28n and 78 + 114n
  cycles after initialization mode ends. Nothing else moves them. AUDCTL and
  SKCTL writes keep the counts and go on with the new clock.
- **Noise** (AHRM 5.5): the polynomial counters depend only on the time since
  initialization mode. `STA SKCTL` + `LDA RANDOM` reads `$1F` in 9-bit mode. The
  channels see the noise one clock apart.
- **Modes**: linked timers, the high-pass filters, volume-only output, two-tone
  resync and force break, and asynchronous receive, which holds timers 3 and 4
  between bytes and makes the sound of a disk load (AHRM 5.6).
- **IRQs** (AHRM 5.7, 14.4): a source sets its IRQST bit only while it is enabled;
  bit 3 shows the idle serial output and is not latched.
- **Keyboard** (AHRM 5.8): a 64-key matrix. A key registers only when no other
  key is down. SKCTL bit 1 stops the scan, SKSTAT shows key, Shift and overrun.
- **Paddles** (AHRM 5.9): the slow scan counts on the 15 kHz clock up to 228, the
  fast scan every cycle up to 229.
- **Output** (AHRM E.2-E.5): measured DAC weights and saturation, the first
  amplifier stage (2.6 ms coupling), the speaker line, and the second stage (24.7
  ms coupling, clipping).

## Serial Port and Disk Drives

- The drive listens while PIA CB2 holds the command line low and runs the frame
  when the line rises. It must be exactly five bytes with a good checksum;
  otherwise the drive stays silent, as it does for other device IDs. Unsupported
  commands get a NAK (AHRM 9.1).
- The drive paces its bytes itself. SERIN keeps the last byte, and a byte that
  comes while the IRQ is pending sets the overrun bit (AHRM 5.6).
- Serial output takes two timer periods per bit and ten bits per byte.
- `A8E/` has drive D1: only; `jsA8E/` can mount D1: to D8:.

## Memory, PIA and Reset

- Chip registers answer at every mirror address; open addresses read `$FF` through
  the XL's pull-ups (AHRM 2.3, 2.5, 4.1, 5.1, 6.1). ANTIC reads chip registers
  through the same access functions as the CPU.
- Both PIA ports have direction and output registers. Port B pins map the OS,
  BASIC and self-test ROMs and the extended memory windows (AHRM 2.5-2.7).
- The Reset key resets the CPU, ANTIC and the PIA and keeps RAM (AHRM 2.4).

## Known Deviations

These apply to both cores.

CPU and bus:

- Only the last bus access of an instruction is performed. Dummy reads and the
  first write of read-modify-write instructions are not; WSYNC handles its own
  double write (AHRM 3.3, 4.9).
- The idle bus byte is exact for opcodes, operands and the final access; stack and
  dummy accesses show an instruction byte instead (AHRM 4.14).

ANTIC:

- PENH and PENV are never latched; light pens and light guns do not work (AHRM 7.4).
- A hires mode on scan line 247 does not disturb vertical blank (AHRM 4.6).
- Abnormal bitmap DMA on back-to-back cycles does not skip addresses in the line
  buffer, and abnormal DMA does not mix its address with display list or
  player/missile fetches (AHRM 4.12).

GTIA:

- With all player/missile DMA off, GTIA does not mistake a display list fetch for
  the missile fetch; it loads nothing (AHRM 6.5).
- The one- or two-clock artifacts when leaving a GTIA mode in mid-line are missing
  (AHRM 6.10).
- Artifact colors of a composite display are missing: hires pixels keep their
  playfield hue on NTSC, and PAL does not blend the hues of neighboring lines
  (AHRM 6.4, D.3, D.5).

POKEY:

- IRQEN writes act at once. The chip needs four cycles to enable and two to
  disable a source (AHRM 5.7).
- An AUDF write is accepted one cycle too late for the reload (AHRM 5.3).
- Keys register at once instead of on the 15 kHz scan, and the mode without
  debounce is missing (AHRM 5.8).
- Two-tone mode does not carry data bits, so there is no cassette output (AHRM 5.6).
- The level of the speaker line against POKEY is an estimate; the AHRM gives no
  figure (E.4).
- Paddles use fixed target values; reads during a count change and the analog
  effects of the capacitors are not modeled (AHRM 5.9).

Peripherals:

- The PIA interrupt flags and IRQ (CA1, CA2, CB1, CB2) are missing, and open
  inputs do not decay (AHRM 2.5).
- Drives use fixed timing, 940 cycles per byte and 3000 to the result, without
  seek or rotation (AHRM 10.5). Disk images cannot be write-protected.
- Holding OPTION at power-on (BASIC off) is a shortcut that answers the OS ROM's
  CONSOL read at `$C49A`; it fits the standard XL OS only.

## Verification

- Native probes in `A8E/tests/` and JavaScript tests in `jsA8E/tests/` check the
  same AHRM examples: DMA slots, NMI and WSYNC timing, scrolling, register write
  positions, collisions, priorities, timer periods, serial frames and more.
- Both cores were compared with each other on 2026-12-29: 512 random programs
  without a differing pixel, 80,000 identical POKEY register states, and the boot
  and game of `d1.atr` without a differing pixel in the compared frames.
- Not done: a comparison with a real machine or with Acid800, and a sweep over
  many commercial titles. See
  [the checklist](../legacy/COLOR_CLOCK_ACCURACY.md).

## Reusable Findings

These help any emulator of these chips, not just this project. Evidence is in the
AHRM sections and tests named; all are implemented in both cores and tested.

1. **Run instructions on their last bus cycle.** Decoding early and executing on
   the last cycle puts operand reads and writes on the right cycle and removes all
   per-register offsets, at almost no cost (AHRM 3.3; `cpu_bus_timing.test.js`).
2. **Latch the interrupt inputs at the end of every cycle**, DMA and halted cycles
   included, and poll the latched value. This alone gives the NMI after a WSYNC
   wait and the lost and taken-over NMIs (AHRM 3.4, 4.8, 4.9; same test).
3. **Treat WSYNC as a window** from write + 2 to cycle 105, not as a jump of the
   cycle counter. DMA delays and read-modify-write cases then follow by themselves
   (AHRM 4.9; same test).
4. **Model playfield DMA as the ring it is.** A table of fetch cycles cannot show
   mid-line DMACTL or HSCROL changes (AHRM 4.11, 4.12; `antic_playfield_dma.test.js`).
5. **Separate ANTIC's shift clock from GTIA's output.** Drawing pixels when their
   data is fetched puts register changes 9-11 color clocks off (AHRM 6.10, Table
   18; `gtia_rendering.test.js`).
6. **Keep POKEY timers as absolute cycles of their next underflow** and derive
   audio, IRQs, linking and two-tone from them. The AHRM's timing examples are
   then direct test cases (AHRM 5.3; `pokey_timers.test.js`).
7. **Let chips answer ANTIC's reads** with their access functions; reading the RAM
   array behind them returns stale values. Inferred from the shared address bus
   and found by comparing the cores; the AHRM does not describe this case.
8. **JavaScript: do not use `| 0` on cycle counters.** They overflow after 2^31
   cycles, about 20 minutes of PAL time (`playfield_rendering.test.js`).
9. **Compare two cores with random programs.** Reset the state for every program;
   otherwise one difference hides all later ones.
