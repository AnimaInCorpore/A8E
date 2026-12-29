(function () {
  "use strict";

  // GTIA's display pipeline, one machine cycle at a time (AHRM 6.5-6.10). It
  // turns ANTIC's ANx codes and the player/missile graphics into colors.

  const FIRST_VISIBLE_CLOCK = 0x22;
  const LAST_VISIBLE_CLOCK = 0xdd;

  // PRIOR bits 6-7
  const GTIA_MODE_LUMINANCES = 1;
  const GTIA_MODE_COLORS = 2;
  const GTIA_MODE_HUES = 3;

  const PRIORITY_SELECT_BAK = 0x100;

  // GTIA priority logic (AHRM 6.7). players holds P0-P3 in bits 0-3 and
  // playfields PF0-PF3 in bits 0-3. Returns the enabled layers: SF0-SF3 in
  // bits 0-3, SP0-SP3 in bits 4-7 and the background SB in bit 8. With
  // PRIOR[3:0] = 0 players and playfields mix; conflicting priority bits can
  // turn every layer off (black).
  function prioritySelect(prior, players, playfields) {
    const pri0 = (prior & 0x01) !== 0;
    const pri1 = (prior & 0x02) !== 0;
    const pri2 = (prior & 0x04) !== 0;
    const pri3 = (prior & 0x08) !== 0;
    const multi = (prior & 0x20) !== 0;
    const pri01 = pri0 || pri1;
    const pri12 = pri1 || pri2;
    const pri23 = pri2 || pri3;
    const pri03 = pri0 || pri3;
    const p0 = (players & 0x01) !== 0;
    const p1 = (players & 0x02) !== 0;
    const p2 = (players & 0x04) !== 0;
    const p3 = (players & 0x08) !== 0;
    const p01 = p0 || p1;
    const p23 = p2 || p3;
    const pf0 = (playfields & 0x01) !== 0;
    const pf1 = (playfields & 0x02) !== 0;
    const pf2 = (playfields & 0x04) !== 0;
    const pf3 = (playfields & 0x08) !== 0;
    const pf01 = pf0 || pf1;
    const pf23 = pf2 || pf3;
    const sp01 = !(pf01 && pri23) && !(pri2 && pf23);
    const sp23 = !p01 && !(pf23 && pri12) && !(pf01 && !pri0);
    const sf3 = pf3 && !(p23 && pri03) && !(p01 && !pri2);
    const sf01 = !(p23 && pri0) && !(p01 && pri01) && !sf3;
    let select = 0;

    if (p0 && sp01) select |= 0x10;
    if (p1 && sp01 && (!p0 || multi)) select |= 0x20;
    if (p2 && sp23) select |= 0x40;
    if (p3 && sp23 && (!p2 || multi)) select |= 0x80;
    if (pf0 && sf01) select |= 0x01;
    if (pf1 && sf01) select |= 0x02;
    if (pf2 && !(p23 && pri03) && !(p01 && !pri2) && !sf3) select |= 0x04;
    if (sf3) select |= 0x08;
    if (!p01 && !p23 && !pf01 && !pf23) select |= PRIORITY_SELECT_BAK;
    return select;
  }

  // prioritySelect() for all PRIOR bits 0-5, players and playfields.
  const PRIORITY_SELECT_TABLE = new Uint16Array(0x4000);
  for (let i = 0; i < PRIORITY_SELECT_TABLE.length; i++) {
    PRIORITY_SELECT_TABLE[i] = prioritySelect(i >> 8, (i >> 4) & 0x0f, i & 0x0f);
  }

  function createApi(cfg) {
    const PIXELS_PER_LINE = cfg.PIXELS_PER_LINE;
    const COLOR_CLOCKS_PER_LINE = PIXELS_PER_LINE / 2;
    const FIRST_VISIBLE_LINE = cfg.FIRST_VISIBLE_LINE;
    const LAST_VISIBLE_LINE = cfg.LAST_VISIBLE_LINE;
    const isHiresMode = cfg.isHiresMode;

    const IO_COLBK = cfg.IO_COLBK;
    const IO_COLPF0 = cfg.IO_COLPF0;
    const IO_COLPF1 = cfg.IO_COLPF1;
    const IO_COLPF2 = cfg.IO_COLPF2;
    const IO_COLPF3 = cfg.IO_COLPF3;
    const IO_COLPM0_TRIG2 = cfg.IO_COLPM0_TRIG2;
    const IO_GRAFM_TRIG1 = cfg.IO_GRAFM_TRIG1;
    const IO_GRAFP0_P1PL = cfg.IO_GRAFP0_P1PL;
    const IO_HPOSM0_P0PF = cfg.IO_HPOSM0_P0PF;
    const IO_HPOSP0_M0PF = cfg.IO_HPOSP0_M0PF;
    const IO_PRIOR = cfg.IO_PRIOR;
    const IO_SIZEM_P0PL = cfg.IO_SIZEM_P0PL;
    const IO_SIZEP0_M0PL = cfg.IO_SIZEP0_M0PL;

    // Runs the player/missile comparators and shift registers for one color
    // clock and returns the objects that show: P0-P3 in bits 0-3, M0-M3 in
    // bits 4-7. A match loads the graphics on top of what is still being
    // shifted out and restarts the size state machine (AHRM 6.5).
    function stepObjects(gtia, sram, clock) {
      const latched = gtia.positionsAndSizes;
      const shift = gtia.shift;
      const shiftState = gtia.shiftState;
      let objects = 0;

      for (let i = 0; i < 8; i++) {
        if (latched[i] === clock) {
          shift[i] |=
            i < 4
              ? sram[IO_GRAFP0_P1PL + i]
              : ((sram[IO_GRAFM_TRIG1] >> (2 * (i - 4))) & 0x03) << 6;
          shiftState[i] = 0;
        }
        if (shift[i] === 0) continue;

        if (shift[i] & 0x80) objects |= 1 << i;
        const size = i < 4 ? latched[8 + i] : latched[12] >> (2 * (i - 4));
        shiftState[i] = (shiftState[i] + 1) & size & 0x03;
        if (shiftState[i] === 0) shift[i] <<= 1;
      }

      return objects;
    }

    // Collisions use the raw object and playfield signals, independent of
    // color and priority (AHRM 6.6).
    function latchCollisions(ram, objects, playfields) {
      const players = objects & 0x0f;
      for (let i = 0; i < 4; i++) {
        if (objects & (0x01 << i)) {
          ram[IO_HPOSM0_P0PF + i] |= playfields;
          ram[IO_SIZEM_P0PL + i] |= players & ~(0x01 << i);
        }
        if (objects & (0x10 << i)) {
          ram[IO_HPOSP0_M0PF + i] |= playfields;
          ram[IO_SIZEP0_M0PL + i] |= players;
        }
      }
    }

    // Colors one color clock. code is its ANx code; pixel is the 4-bit pixel
    // of the GTIA modes and muted says that its second half was background.
    function drawColorClock(ctx, clock, prior, gtiaMode, code, pixel, muted, objects) {
      const io = ctx.ioData;
      const sram = ctx.sram;
      const hires = io.gtiaOutput.hires;
      let players = objects & 0x0f;
      const missiles = objects >> 4;
      let playfields = 0;
      let luminanceBits = 0;
      let background = sram[IO_COLBK];
      let fifthPlayer = sram[IO_COLPF3];

      if (gtiaMode === 0) {
        if (code & 0x04) {
          if (hires) {
            // The priority logic sees PF2 everywhere, the collision logic only
            // on the 1-bits (AHRM 6.8).
            playfields = 0x04;
            luminanceBits = code & 0x03;
          } else {
            playfields = 0x01 << (code & 0x03);
          }
        }
      } else if (gtiaMode === GTIA_MODE_LUMINANCES) {
        background |= pixel;
        fifthPlayer |= pixel;
      } else if (gtiaMode === GTIA_MODE_HUES) {
        // Pixel 0 always has luminance 0.
        background = pixel ? background | (pixel << 4) : background & 0xf0;
        fifthPlayer = pixel ? fifthPlayer | (pixel << 4) : fifthPlayer & 0xf0;
      } else if (pixel & 0x04 && !muted) {
        playfields = 0x01 << (pixel & 0x03);
      }

      if (objects) {
        const collides = gtiaMode !== 0 || !hires || luminanceBits !== 0;
        latchCollisions(ctx.ram, objects, collides ? playfields : 0);
      }

      // Mode 10 codes 0-3 act like players 0-3, but do not collide (AHRM 6.9).
      if (gtiaMode === GTIA_MODE_COLORS && pixel < 4) players |= 0x01 << pixel;

      // Missiles count as their players, or as PF3 with the fifth player.
      if (!(prior & 0x10)) players |= missiles;
      else if (missiles) playfields |= 0x08;

      const select =
        PRIORITY_SELECT_TABLE[((prior & 0x3f) << 8) | (players << 4) | playfields];
      let color = select & PRIORITY_SELECT_BAK ? background : 0;
      if (select & 0x0f) {
        if (select & 0x01) color |= sram[IO_COLPF0];
        if (select & 0x02) color |= sram[IO_COLPF1];
        if (select & 0x04) color |= sram[IO_COLPF2];
        if (select & 0x08) color |= fifthPlayer;
      }
      if (select & 0xf0) {
        for (let i = 0; i < 4; i++) {
          if (select & (0x10 << i)) color |= sram[IO_COLPM0_TRIG2 + i];
        }
      }

      // The PF1 luminance lands on the 1-bits on top of anything (AHRM 6.8).
      const pixels = io.videoOut.pixels;
      const index = io.video.currentDisplayLine * PIXELS_PER_LINE + 2 * clock;
      const bright = (color & 0xf0) | (sram[IO_COLPF1] & 0x0f);
      pixels[index] = luminanceBits & 0x02 ? bright : color;
      pixels[index + 1] = luminanceBits & 0x01 ? bright : color;
    }

    // Outputs color clocks 2 * cycle - 1 and 2 * cycle.
    function drawCycle(ctx, cycle) {
      const io = ctx.ioData;
      const sram = ctx.sram;
      const gtia = io.gtiaOutput;
      const codes = io.drawLine.anCodes; // color clocks 2w - 2 to 2w + 1
      const priorHistory = gtia.priorHistory;
      const latched = gtia.positionsAndSizes;
      const prior = sram[IO_PRIOR];
      const secondMode = priorHistory[0] >> 6;
      let firstMode = priorHistory[1] >> 6;
      const displayLine = io.video.currentDisplayLine;
      const visibleLine =
        displayLine >= FIRST_VISIBLE_LINE && displayLine <= LAST_VISIBLE_LINE;
      const clock = 2 * cycle;

      // Mode 10 turns on one color clock early (AHRM 6.10).
      if (firstMode === 0 && secondMode === GTIA_MODE_COLORS) firstMode = secondMode;

      // ANTIC announces hires lines during horizontal blank; any GTIA mode
      // ends hires until the next line (AHRM 6.8).
      if (clock < FIRST_VISIBLE_CLOCK) {
        gtia.hires = isHiresMode(io.currentDisplayListCommand);
      }
      if (firstMode) gtia.hires = false;

      // The GTIA modes pair color clocks by their position, whatever ANTIC's
      // scroll offset is. Mode 10 lags by one color clock (AHRM 6.9).
      if (visibleLine && clock > FIRST_VISIBLE_CLOCK && clock - 1 <= LAST_VISIBLE_CLOCK) {
        drawColorClock(
          ctx,
          clock - 1,
          priorHistory[0],
          firstMode,
          codes[1],
          ((codes[0] & 0x03) << 2) | (codes[1] & 0x03),
          !(codes[1] & 0x04),
          gtia.objects[0],
        );
      }
      if (secondMode) gtia.hires = false;
      if (visibleLine && clock >= FIRST_VISIBLE_CLOCK && clock <= LAST_VISIBLE_CLOCK) {
        const pair = secondMode === GTIA_MODE_COLORS ? 0 : 2;
        drawColorClock(
          ctx,
          clock,
          prior,
          secondMode,
          codes[2],
          ((codes[pair] & 0x03) << 2) | (codes[pair + 1] & 0x03),
          !(codes[pair + 1] & 0x04),
          gtia.objects[1],
        );
      }

      priorHistory[1] = priorHistory[0];
      priorHistory[0] = prior;

      // The objects run through blanking, too (AHRM 6.5).
      gtia.objects[0] = stepObjects(gtia, sram, (clock + 1) % COLOR_CLOCKS_PER_LINE);
      gtia.objects[1] = stepObjects(gtia, sram, (clock + 2) % COLOR_CLOCKS_PER_LINE);
      for (let i = 0; i < latched.length; i++) latched[i] = sram[IO_HPOSP0_M0PF + i];
    }

    return {
      drawCycle: drawCycle,
    };
  }

  window.A8EGtia = {
    createApi: createApi,
  };
})();
