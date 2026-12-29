(function () {
  "use strict";

  // ANTIC's playfield, one machine cycle at a time (AHRM 4.4, 4.5, 4.11,
  // 4.12). An 8-bit ring, the DMA clock, times the fetches, and a 4-bit ring,
  // the shift clock, times the pixels. The result are ANx codes, which GTIA
  // turns into colors.

  // DMA clock bit n is set n cycles after the start of a slot.
  const DMA_CLOCK_START = 0x01;
  const DMA_CLOCK_NAME = 0x02;
  const DMA_CLOCK_BITMAP = 0x08;
  const DMA_CLOCK_CHARACTER = 0x10;
  const DMA_CLOCK_LOAD = 0x80;

  const CHARACTER_FETCH_DELAY = 3; // character name to character data
  const CHARACTER_LOAD_DELAY = 3; // character data to shift register
  const BITMAP_LOAD_DELAY = 4; // bitmap data to shift register
  const PIPELINE_MASK = 7;

  const LAST_PLAYFIELD_DMA_CYCLE = 105;
  const LINE_BUFFER_SIZE = 48;
  const LINE_BUFFER_ADDRESSES = 63; // period of the address counter (AHRM 4.12)

  // ANx codes of the pixel values 0-3, one per nibble (AHRM 6.9, Table 17).
  const CODES_HIRES = 0x7654;
  const CODES_HIRES_INVERTED = 0x4567;
  const CODES_FOUR_COLORS = 0x6540;
  const CODES_FIFTH_COLOR = 0x7540; // modes 4-5: the third color is PF3
  const CODES_TWO_COLORS = 0x0040;

  // Display window in color clocks per playfield width (AHRM 4.2).
  const WINDOW_START = [0, 64, 48, 44];
  const WINDOW_END = [0, 192, 208, 222];

  function modeInfo(lines, cyclesPerByte, shiftTaps, bitsPerPixel, codes) {
    return {
      lines: lines, // scan lines per mode line
      cyclesPerByte: cyclesPerByte, // length of the DMA clock ring, 0: no playfield
      shiftTaps: shiftTaps, // bits of the shift clock ring that shift
      bitsPerPixel: bitsPerPixel,
      codes: codes,
    };
  }

  // Playfield modes (AHRM 4.4, 4.5 and 4.12, Table 7).
  const MODE_INFO = [
    modeInfo(1, 0, 0x0, 0, 0),
    modeInfo(1, 0, 0x0, 0, 0),
    modeInfo(8, 2, 0xf, 2, CODES_HIRES),
    modeInfo(10, 2, 0xf, 2, CODES_HIRES),
    modeInfo(8, 2, 0xf, 2, CODES_FOUR_COLORS),
    modeInfo(16, 2, 0xf, 2, CODES_FOUR_COLORS),
    modeInfo(8, 4, 0xf, 1, CODES_TWO_COLORS),
    modeInfo(16, 4, 0xf, 1, CODES_TWO_COLORS),
    modeInfo(8, 8, 0x1, 2, CODES_FOUR_COLORS),
    modeInfo(4, 8, 0x5, 1, CODES_TWO_COLORS),
    modeInfo(4, 4, 0x5, 2, CODES_FOUR_COLORS),
    modeInfo(2, 4, 0xf, 1, CODES_TWO_COLORS),
    modeInfo(1, 4, 0xf, 1, CODES_TWO_COLORS),
    modeInfo(2, 2, 0xf, 2, CODES_FOUR_COLORS),
    modeInfo(1, 2, 0xf, 2, CODES_FOUR_COLORS),
    modeInfo(1, 2, 0xf, 2, CODES_HIRES),
  ];

  function isHiresMode(instruction) {
    return MODE_INFO[instruction & 0x0f].codes === CODES_HIRES;
  }

  function createApi(cfg) {
    const CPU = cfg.CPU;
    const anticRead = cfg.anticRead;
    const FIRST_VISIBLE_LINE = cfg.FIRST_VISIBLE_LINE;
    const LAST_VISIBLE_LINE = cfg.LAST_VISIBLE_LINE;
    const IO_CHACTL = cfg.IO_CHACTL;
    const IO_CHBASE = cfg.IO_CHBASE;
    const IO_DMACTL = cfg.IO_DMACTL;
    const IO_HSCROL = cfg.IO_HSCROL;

    // What a fetch without a DMA cycle reads: the CPU's bus activity, or
    // nothing while a refresh cycle holds the bus (AHRM 4.14).
    function readIdleBus(ctx, cycle) {
      if (
        cycle === LAST_PLAYFIELD_DMA_CYCLE + 1 &&
        ctx.ioData.drawLine.refreshDmaPending
      ) {
        return 0xff;
      }
      return CPU.busByte(ctx, ctx.ioData.clock);
    }

    // AHRM 4.4: a CHBASE write takes effect two cycles later.
    function currentChbase(io, sram) {
      const timing = io.chbaseTiming;
      const rawValue = sram[IO_CHBASE];
      if (!timing.initialized) {
        timing.initialized = true;
        timing.rawValue = rawValue;
        timing.activeValue = rawValue;
        timing.pendingClock = -1;
      } else if (rawValue !== timing.rawValue) {
        timing.rawValue = rawValue;
        timing.pendingValue = rawValue;
        if (timing.pendingClock < 0) timing.pendingClock = io.clock + 2;
      }
      if (timing.pendingClock >= 0 && io.clock >= timing.pendingClock) {
        timing.activeValue = timing.pendingValue;
        timing.pendingClock = -1;
      }
      return timing.activeValue;
    }

    // Moves the DMA clock on by one cycle and starts or stops the playfield.
    // DMACTL and HSCROL only move the start and stop positions, so a change in
    // mid-line can miss one of them (AHRM 4.11, 4.12).
    function stepDmaClock(io, sram, cycle) {
      const line = io.drawLine;
      const instruction = io.currentDisplayListCommand;
      const cyclesPerByte = MODE_INFO[instruction & 0x0f].cyclesPerByte;
      const displayLine = io.video.currentDisplayLine;

      if (
        cyclesPerByte === 0 ||
        displayLine < FIRST_VISIBLE_LINE ||
        displayLine > LAST_VISIBLE_LINE
      ) {
        line.dmaClock = 0;
        return;
      }

      let dmaClock =
        ((line.dmaClock << 1) |
          ((line.dmaClock >> (cyclesPerByte - 1)) & DMA_CLOCK_START)) &
        0xff;
      let fetchWidth = sram[IO_DMACTL] & 0x03;
      let scrollDelay = 0;

      if (instruction & 0x10) {
        scrollDelay = (sram[IO_HSCROL] & 0x0f) >> 1;
        if (fetchWidth === 1 || fetchWidth === 2) fetchWidth++;
      }

      const position = cycle - scrollDelay;
      if (fetchWidth !== 0 && position === 33 - 8 * fetchWidth) {
        dmaClock |= DMA_CLOCK_START;
        line.lineBufferIndex = 0;
      } else if (
        (fetchWidth !== 0 && position === 81 + 8 * fetchWidth) ||
        position === 105 // the wide stop always works
      ) {
        dmaClock &= ~DMA_CLOCK_START;
      }
      line.dmaClock = dmaClock;
    }

    function characterAddress(io, sram, mode, name) {
      const base = currentChbase(io, sram) << 8;
      let row = io.modeLineRowCounter;
      if (mode === 5 || mode === 7) row >>= 1;
      row &= 0x07;
      if (sram[IO_CHACTL] & 0x04) row ^= 0x07;
      return mode >= 6
        ? (base & 0xfe00) | ((name & 0x3f) << 3) | row
        : (base & 0xfc00) | ((name & 0x7f) << 3) | row;
    }

    // Queues character data for the shift register. The name selects the colors
    // (AHRM 4.4), and rows without a glyph row are blank (AHRM 4.4, 4.7).
    function queueCharacter(io, sram, mode, name, data) {
      const line = io.drawLine;
      const slot = (io.clock + CHARACTER_LOAD_DELAY) & PIPELINE_MASK;
      let codes = MODE_INFO[mode].codes;

      if (mode < 4) {
        const row = io.modeLineRowCounter;
        const descender = (name & 0x7f) >= 0x60;
        if (
          (!descender && (row === 8 || row === 9)) ||
          (descender && mode === 3 && row < 2) ||
          (name & 0x80 && sram[IO_CHACTL] & 0x01)
        ) {
          data = 0;
        }
        if (name & 0x80 && sram[IO_CHACTL] & 0x02) codes = CODES_HIRES_INVERTED;
      } else if (mode < 6) {
        if (name & 0x80) codes = CODES_FIFTH_COLOR;
      } else {
        codes += (name & 0xc0) >> 2; // PF0-PF3 for a set bit
      }

      line.graphics[slot] = data;
      line.codes[slot] = codes;
    }

    // Runs the playfield fetches of one cycle and returns true if they take
    // the bus. Names and bitmap data come from memory on the first scan line
    // of a mode line and from the line buffer afterwards; character data is
    // always fetched. Fetches without DMA still count and load what is on the
    // bus (AHRM 4.11).
    function playfieldDma(ctx, cycle) {
      const io = ctx.ioData;
      const sram = ctx.sram;
      const line = io.drawLine;

      stepDmaClock(io, sram, cycle);
      if (line.dmaClock === 0) return false;

      const mode = io.currentDisplayListCommand & 0x0f;
      const characterMode = mode < 8;
      const buffer =
        (line.dmaClock & (characterMode ? DMA_CLOCK_NAME : DMA_CLOCK_BITMAP)) !== 0;
      const character = characterMode && (line.dmaClock & DMA_CLOCK_CHARACTER) !== 0;
      if (!buffer && !character) return false;

      const fill = buffer && io.firstRowScanline;
      const dmaEnabled = (sram[IO_DMACTL] & 0x03) !== 0;
      const busFree = dmaEnabled && cycle <= LAST_PLAYFIELD_DMA_CYCLE;
      let name = 0;
      let value = 0;
      let address = 0xffff;

      // Overlapping fetches AND their addresses and share the data (AHRM 4.12).
      if (character) {
        name = line.names[io.clock & PIPELINE_MASK];
        address &= characterAddress(io, sram, mode, name);
      }
      if (fill) {
        const scan = io.displayMemoryAddress;
        address &= scan;
        io.displayMemoryAddress = (scan & 0xf000) | ((scan + 1) & 0x0fff);
      }
      if (fill || character) {
        value = busFree ? anticRead(ctx, address) : readIdleBus(ctx, cycle);
      }

      if (character) queueCharacter(io, sram, mode, name, value);
      if (buffer) {
        const index = line.lineBufferIndex;
        line.lineBufferIndex = (index + 1) % LINE_BUFFER_ADDRESSES;
        if (index >= LINE_BUFFER_SIZE) {
          value = 0xff; // no memory behind the last addresses
        } else if (fill) {
          line.playfieldLineBuffer[index] = value;
        } else {
          value = line.playfieldLineBuffer[index];
        }

        if (characterMode) {
          // Bit 7 keeps its last state while playfield DMA is off (AHRM 4.4).
          if (dmaEnabled) line.nameBit7 = value & 0x80;
          line.names[(io.clock + CHARACTER_FETCH_DELAY) & PIPELINE_MASK] =
            (value & 0x7f) | line.nameBit7;
        } else {
          const slot = (io.clock + BITMAP_LOAD_DELAY) & PIPELINE_MASK;
          line.graphics[slot] = value;
          line.codes[slot] = MODE_INFO[mode].codes;
        }
      }

      return busFree && (fill || character);
    }

    // Shifts out color clocks 2 * cycle and 2 * cycle + 1 as ANx codes.
    function shiftPlayfield(ctx, cycle) {
      const io = ctx.ioData;
      const sram = ctx.sram;
      const line = io.drawLine;
      const anCodes = line.anCodes;
      const instruction = io.currentDisplayListCommand;
      const mode = MODE_INFO[instruction & 0x0f];
      const bitsPerPixel = mode.bitsPerPixel;
      const delay = (instruction & 0x10) !== 0 && (sram[IO_HSCROL] & 0x01) !== 0;
      const width = sram[IO_DMACTL] & 0x03;
      const windowStart = WINDOW_START[width];
      const windowEnd = WINDOW_END[width];

      anCodes[0] = anCodes[2];
      anCodes[1] = anCodes[3];

      if (cycle < 8) {
        line.shiftClock = 0;
        line.shiftRegister = 0;
        line.shiftCodes = mode.codes;
      }

      for (let i = 0; i < 2; i++) {
        const clock = 2 * cycle + i;

        line.shiftClock = ((line.shiftClock << 1) | (line.shiftClock >> 3)) & 0x0f;
        if (line.shiftClock & mode.shiftTaps) {
          line.shiftRegister = (line.shiftRegister << bitsPerPixel) & 0xff;
        }
        if (i === 0 && cycle >= 8 && line.dmaClock & DMA_CLOCK_LOAD) {
          const slot = io.clock & PIPELINE_MASK;
          line.shiftClock |= 0x01;
          line.shiftRegister |= line.graphics[slot];
          line.shiftCodes = line.codes[slot];
        }

        const pixel = line.shiftRegister >> (8 - bitsPerPixel);
        const code = (line.shiftCodes >> (4 * pixel)) & 0x07;
        // HSCROL bit 0 delays the pixels, not the window (AHRM 4.7).
        anCodes[2 + i] =
          clock < windowStart || clock >= windowEnd
            ? 0
            : delay
              ? line.delayedCode
              : code;
        line.delayedCode = code;
      }
    }

    return {
      playfieldDma: playfieldDma,
      readIdleBus: readIdleBus,
      shiftPlayfield: shiftPlayfield,
    };
  }

  window.A8EPlayfield = {
    MODE_INFO: MODE_INFO,
    createApi: createApi,
    isHiresMode: isHiresMode,
  };
})();
