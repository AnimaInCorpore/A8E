# Color-Clock Accuracy: Verification Checklist

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

The timing model is implemented in both cores and described in
[implementation/HARDWARE_MODEL.md](../implementation/HARDWARE_MODEL.md),
including the known deviations. This file only tracks what still has to be
checked against real content.

The [AHRM](/AHRM/index.md) decides what is right. The old renderer in
`legacy/A8E_experimental/Atari.c` is a second source for ideas only.

## Done

- **AHRM examples** (2026-12-29): the native probes and the JavaScript tests check
  the DMA slots of the playfield modes, widths and scrolling, refresh, WSYNC, NMI,
  VSCROL and VCOUNT deadlines, abnormal DMA, and the color clocks from which
  register writes show.
- **Core against core** (2026-12-29): 512 random programs and the compared frames
  of `d1.atr` show no differing pixel.
- **Real software** (2026-12-29): BASIC starts, and `d1.atr` (DOS 2.x and a game
  with a DLI color title) loads and runs in both cores.

## Open

1. **Content sweep.** Run titles with display list and raster effects in both
   cores and look for DLI, scrolling, player/missile and sound errors. Good
   candidates: Arkanoid, Atomix Plus!, Hard Hat Mack, Jumpjet, Miner 2049er,
   Mr. Do's Castle, Polar Pierre, Rescue on Fractalus, Space Shuttle, Tomahawk,
   World Championship Karate, and GTIA 9++ demos. The disk images are not part of
   the repository.
2. **Accuracy test suites**, such as Acid800, or a comparison with a real machine.
3. **Title-specific differences.** Note them here until they are fixed or accepted.
   None are known.

Remove this file when the open points are done.
