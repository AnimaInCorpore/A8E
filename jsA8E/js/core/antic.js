(function () {
  "use strict";

  function createApi(cfg) {
    const CPU = cfg.CPU;
    const fixedAdd = cfg.Util.fixedAdd;
    // ANTIC DMA reads, which may see extended memory the CPU does not.
    const anticRead = cfg.anticRead;

    const CYCLES_PER_LINE = cfg.CYCLES_PER_LINE;
    const LINES_PER_SCREEN = cfg.LINES_PER_SCREEN;
    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const FIRST_VISIBLE_LINE = cfg.FIRST_VISIBLE_LINE;
    const LAST_VISIBLE_LINE = cfg.LAST_VISIBLE_LINE;

    const NMI_DLI = cfg.NMI_DLI;
    const NMI_VBI = cfg.NMI_VBI;

    const IRQ_SERIAL_OUTPUT_DATA_NEEDED = cfg.IRQ_SERIAL_OUTPUT_DATA_NEEDED;
    const raisePokeyIrq = cfg.raisePokeyIrq;
    const setSerialOutputIdle = cfg.setSerialOutputIdle;

    const IO_VCOUNT = cfg.IO_VCOUNT;
    const IO_NMIEN = cfg.IO_NMIEN;
    const IO_NMIRES_NMIST = cfg.IO_NMIRES_NMIST;
    const IO_DMACTL = cfg.IO_DMACTL;
    const IO_VSCROL = cfg.IO_VSCROL;
    const IO_GRACTL = cfg.IO_GRACTL;
    const IO_GRAFM_TRIG1 = cfg.IO_GRAFM_TRIG1;
    const IO_GRAFP0_P1PL = cfg.IO_GRAFP0_P1PL;
    const IO_PMBASE = cfg.IO_PMBASE;
    const IO_VDELAY = cfg.IO_VDELAY;

    const MODE_INFO = window.A8EPlayfield.MODE_INFO;
    const playfieldApi = window.A8EPlayfield.createApi(cfg);
    const playfieldDma = playfieldApi.playfieldDma;
    const readIdleBus = playfieldApi.readIdleBus;
    const shiftPlayfield = playfieldApi.shiftPlayfield;
    const drawGtiaCycle = cfg.drawGtiaCycle;
    const pokey = cfg.pokey;
    const currentCycle = cfg.currentCycle;
    const cycleTimedEventUpdate = cfg.cycleTimedEventUpdate;
    const DLI_HORIZONTAL_OFFSET = 7;
    const DISPLAY_LIST_INSTRUCTION_CYCLE = 1;
    const DISPLAY_LIST_ADDRESS_CYCLE_0 = 6;
    const DISPLAY_LIST_ADDRESS_CYCLE_1 = 7;
    const REFRESH_FIRST_CYCLE = 25;
    const REFRESH_LAST_CYCLE = 57;
    const REFRESH_INTERVAL = 4;
    const VCOUNT_UPDATE_CYCLE = 111;
    // ANTIC display list command bits
    const ANTIC_DLI_BIT = 0x80;
    const ANTIC_LMS_BIT = 0x40;
    const ANTIC_VSCROL_BITS = 0x70;
    const ANTIC_MODE_BITS = 0x0f;
    const ANTIC_JUMP_INSTRUCTION = 0x01;
    const ANTIC_JVB_INSTRUCTION = 0x41;
    const ANTIC_JVB_DLI_INSTRUCTION = 0xc1;
    const ANTIC_CMD_MASK_DLI_JMP = 0x4f; // Isolates DLI, LMS, and instruction bits
    const ANTIC_CMD_MASK_JVB_DLI = 0xcf; // Isolates replayed JVB+DLI pattern

    function resetNmiTiming(ctx) {
      const timing = ctx.ioData.nmiTiming;
      const nmien = ctx.sram[IO_NMIEN] & (NMI_DLI | NMI_VBI);
      timing.enabledByCycle7 = nmien;
      timing.enabledByCycle8 = nmien;
      timing.enabledOnCycle7Mask = 0;
      return timing;
    }

    function currentLineNmiState(io, bit) {
      const timing = io.nmiTiming;
      if ((timing.enabledByCycle8 & bit) === 0) {
        return { enabled: false, delayOneCycle: false };
      }
      if ((timing.enabledOnCycle7Mask & bit) !== 0) {
        return { enabled: true, delayOneCycle: true };
      }
      if ((timing.enabledByCycle7 & bit) !== 0) {
        return { enabled: true, delayOneCycle: false };
      }
      return { enabled: false, delayOneCycle: false };
    }

    // Reads a 16-bit address from the display list. The list wraps within its
    // 1K block, even inside an instruction (AHRM 4.6).
    function fetchDisplayListAddress(ctx) {
      const io = ctx.ioData;
      const low = anticRead(ctx, io.displayListAddress);
      io.displayListAddress = fixedAdd(io.displayListAddress, 0x03ff, 1);
      const high = anticRead(ctx, io.displayListAddress);
      io.displayListAddress = fixedAdd(io.displayListAddress, 0x03ff, 1);
      return low | (high << 8);
    }

    // Starts the row counter of a new mode line (AHRM 4.7). The 4-bit counter
    // starts at 0, or at VSCROL when the line enters a vertically scrolled
    // region. It normally runs to the static end row; the first line after a
    // scrolled region instead ends when the counter matches the live VSCROL
    // value.
    function startModeLine(ctx, oldInstruction) {
      const io = ctx.ioData;
      const instruction = io.currentDisplayListCommand;
      const mode = instruction & ANTIC_MODE_BITS;
      const vscrol = ctx.sram[IO_VSCROL] & 0x0f;
      const jvb = (instruction & ANTIC_CMD_MASK_DLI_JMP) === ANTIC_JVB_INSTRUCTION;
      const wasScrolled = (oldInstruction & 0x2f) >= 0x22;
      const isScrolled = (instruction & 0x2f) >= 0x22;
      // Region entry: values above the natural end row wrap the 4-bit counter
      // and extend the mode line (GTIA 9++).
      const startRow = isScrolled && !wasScrolled ? vscrol : 0;
      const scrollExit = wasScrolled && !isScrolled;
      // A jump is one blank line; bits 4-6 are not a count (AHRM 4.6).
      const endRow =
        mode === 0
          ? (instruction & ANTIC_VSCROL_BITS) >> 4
          : MODE_INFO[mode].lines - 1;
      const dli = (instruction & ANTIC_DLI_BIT) !== 0;

      io.modeLineRowCounter = startRow;
      io.modeLineEndRow = endRow;
      io.modeLineScrollExit = scrollExit;
      io.modeLineExitDli = scrollExit && dli && !jvb;
      io.modeLineEndsThisLine = false;
      io.firstRowScanline = mode > ANTIC_JUMP_INSTRUCTION;

      const lastRows = ((scrollExit ? vscrol : endRow) - startRow) & 0x0f;
      // The DLI comes on the last scan line. Exit lines are armed at cycle 6 of
      // the scanline whose row counter matches VSCROL (AHRM 4.8).
      if (dli && !io.modeLineExitDli) {
        // JVB mode line height is one scanline while replayed.
        io.dliCycle =
          io.displayListFetchCycle +
          (jvb ? 0 : lastRows) * CYCLES_PER_LINE +
          DLI_HORIZONTAL_OFFSET;
        cycleTimedEventUpdate(ctx);
      }

      // JVB waits for vertical blank.
      io.nextDisplayListLine = jvb
        ? FIRST_VISIBLE_LINE
        : io.video.currentDisplayLine + lastRows + 1;
    }

    // Display list step on cycle 1 of a scan line (AHRM 4.6).
    function fetchLine(ctx) {
      const io = ctx.ioData;
      const drawLine = io.drawLine;
      const displayLine = io.video.currentDisplayLine;
      const oldInstruction = io.currentDisplayListCommand;
      const addressDma = (ctx.sram[IO_DMACTL] & 0x20) !== 0;

      if (displayLine < FIRST_VISIBLE_LINE || displayLine > LAST_VISIBLE_LINE) {
        io.nextDisplayListLine = FIRST_VISIBLE_LINE;
        return;
      }

      if (displayLine !== io.nextDisplayListLine) {
        // A jump that ends a scrolled region loads its target again on every
        // further line.
        if (
          (oldInstruction & ANTIC_CMD_MASK_DLI_JMP) !== ANTIC_JUMP_INSTRUCTION ||
          !addressDma
        ) {
          return;
        }
      } else {
        // Without display list DMA the last instruction repeats, without its
        // address bytes.
        if (drawLine.displayListDma) {
          drawLine.displayListInstructionDmaPending = 1;
          io.currentDisplayListCommand = anticRead(ctx, io.displayListAddress);
          io.displayListAddress = fixedAdd(io.displayListAddress, 0x03ff, 1);
        }
        startModeLine(ctx, oldInstruction);
      }

      // Jumps and LMS read an address on cycles 6 and 7 (AHRM 4.14). On blank
      // lines bit 6 is part of the line count.
      if (addressDma) {
        const instruction = io.currentDisplayListCommand;
        const mode = instruction & ANTIC_MODE_BITS;
        if (mode === ANTIC_JUMP_INSTRUCTION) {
          io.displayListAddress = fetchDisplayListAddress(ctx);
          drawLine.displayListAddressDmaRemaining = 2;
        } else if (mode !== 0 && instruction & ANTIC_LMS_BIT) {
          io.displayMemoryAddress = fetchDisplayListAddress(ctx);
          drawLine.displayListAddressDmaRemaining = 2;
        }
      }
    }

    function pmgFetchAddress(sram, hires, displayLine, offset) {
      const base = (sram[IO_PMBASE] << 8) & (hires ? 0xf800 : 0xfc00);
      return hires ? base + offset + displayLine : base + (offset >> 1) + (displayLine >> 1);
    }

    // Player/missile DMA runs on scan lines 8-247 only (AHRM 4.13). ANTIC
    // always takes the bus cycle; GRACTL and VDELAY only decide whether GTIA
    // loads the data. VDELAY masks the load on even scan lines per object:
    // bits 0-3 for missiles 0-3, bits 4-7 for players 0-3 (AHRM 6.5, 14.3).
    // Returns whether the fetch takes the bus.
    function pmgDma(ctx, cycle) {
      const io = ctx.ioData;
      const sram = ctx.sram;
      const displayLine = io.video.currentDisplayLine;
      const dmactl = io.drawLine.pmgDmactl;
      const playerDma = (dmactl & 0x08) !== 0;
      // Missile DMA stays active when player DMA is enabled.
      const missileDma = (dmactl & 0x0c) !== 0;
      const hires = (dmactl & 0x10) !== 0;

      if (
        !missileDma ||
        displayLine < FIRST_VISIBLE_LINE ||
        displayLine > LAST_VISIBLE_LINE
      ) {
        return false;
      }

      // VDELAY bits whose objects keep their old latch on this scan line.
      const vdelayHeld = displayLine & 0x01 ? 0 : sram[IO_VDELAY];

      if (cycle === 0) {
        if (sram[IO_GRACTL] & 0x01) {
          // Each missile has its own 2-bit field and VDELAY bit.
          let keepMask = 0;
          if (vdelayHeld & 0x01) keepMask |= 0x03;
          if (vdelayHeld & 0x02) keepMask |= 0x0c;
          if (vdelayHeld & 0x04) keepMask |= 0x30;
          if (vdelayHeld & 0x08) keepMask |= 0xc0;
          const data = anticRead(ctx, pmgFetchAddress(sram, hires, displayLine, 0x300));
          sram[IO_GRAFM_TRIG1] = (sram[IO_GRAFM_TRIG1] & keepMask) | (data & ~keepMask);
        }
        return true;
      }

      if (cycle >= 2 && cycle <= 5) {
        const player = cycle - 2;
        if (sram[IO_GRACTL] & 0x02 && !(vdelayHeld & (0x10 << player))) {
          // Without player DMA, GTIA loads what the CPU has on the bus (AHRM 6.5).
          sram[IO_GRAFP0_P1PL + player] = playerDma
            ? anticRead(ctx, pmgFetchAddress(sram, hires, displayLine, 0x400 + 0x100 * player))
            : readIdleBus(ctx, cycle);
        }
        return playerDma;
      }

      return false;
    }

    // Runs ANTIC's DMA for one cycle and returns whether it takes the bus.
    function runDmaCycle(ctx, cycle) {
      const io = ctx.ioData;
      const drawLine = io.drawLine;
      const dmactl = ctx.sram[IO_DMACTL];
      let dma = cycle <= 5 && pmgDma(ctx, cycle);

      // AHRM 4.13: P/M DMA sees a DMACTL write two cycles later.
      drawLine.pmgDmactl = dmactl;

      if (cycle === 0) {
        // AHRM 4.6: too late for a DMACTL write on this cycle.
        drawLine.displayListDma = (dmactl & 0x20) !== 0;
      } else if (cycle === DISPLAY_LIST_INSTRUCTION_CYCLE) {
        fetchLine(ctx);
        if (drawLine.displayListInstructionDmaPending) dma = true;
        drawLine.displayListInstructionDmaPending = 0;
      } else if (
        drawLine.displayListAddressDmaRemaining &&
        (cycle === DISPLAY_LIST_ADDRESS_CYCLE_0 || cycle === DISPLAY_LIST_ADDRESS_CYCLE_1)
      ) {
        dma = true;
        drawLine.displayListAddressDmaRemaining--;
      }

      if (playfieldDma(ctx, cycle)) dma = true;

      // A blocked refresh cycle waits for the next free cycle; only one can
      // wait, further ones are dropped (AHRM 4.14).
      if (
        cycle >= REFRESH_FIRST_CYCLE &&
        cycle <= REFRESH_LAST_CYCLE &&
        (cycle - REFRESH_FIRST_CYCLE) % REFRESH_INTERVAL === 0
      ) {
        drawLine.refreshDmaPending = 1;
      }
      if (drawLine.refreshDmaPending && !dma) {
        drawLine.refreshDmaPending = 0;
        dma = true;
      }

      return dma;
    }

    // One machine cycle: ANTIC's DMA, its shift register, timed events, the
    // CPU and GTIA's output.
    function clockAction(ctx) {
      const io = ctx.ioData;
      const cycle = io.clock - io.displayListFetchCycle;

      if (cycle >= VCOUNT_UPDATE_CYCLE) {
        const displayLine = io.video.currentDisplayLine;
        // AHRM 4.10: cycle 111 of the last line reads $9C (PAL) or $83 (NTSC).
        const nextLine =
          displayLine === LINES_PER_SCREEN - 1 && cycle !== VCOUNT_UPDATE_CYCLE
            ? 0
            : displayLine + 1;
        ctx.ram[IO_VCOUNT] = nextLine >> 1;
      }

      // AHRM 4.8: a VSCROL write affects whether the DLI fires on this scanline
      // only through cycle 5, so the exit-line DLI decision is evaluated once
      // the beam reaches cycle 6.
      if (
        cycle === 6 &&
        io.modeLineExitDli &&
        io.modeLineRowCounter === (ctx.sram[IO_VSCROL] & 0x0f)
      ) {
        io.dliCycle = io.displayListFetchCycle + DLI_HORIZONTAL_OFFSET;
        cycleTimedEventUpdate(ctx);
      }

      // AHRM 4.7: the final row of a scrolled region is determined by the
      // VSCROL value as of cycle 108, so the comparison latches once the beam
      // reaches cycle 109.
      if (cycle === 109 && io.modeLineScrollExit) {
        io.modeLineEndsThisLine =
          io.modeLineRowCounter === (ctx.sram[IO_VSCROL] & 0x0f);
      }

      const dma = runDmaCycle(ctx, cycle);
      if (dma) ctx.cycleCounter++;
      shiftPlayfield(ctx, cycle);

      if (
        ctx.ioBeamTimedEventCycle <= io.clock ||
        ctx.ioMasterTimedEventCycle <= io.clock
      ) {
        ioCycleTimedEvent(ctx);
      }
      CPU.clock(ctx, io.clock, dma);
      drawGtiaCycle(ctx, cycle);
      io.clock++;
    }

    function drawLine(ctx) {
      const io = ctx.ioData;
      if (io.clock < io.displayListFetchCycle) io.clock = io.displayListFetchCycle;
      for (let i = 0; i < CYCLES_PER_LINE; i++) clockAction(ctx);
    }

    // Called after each drawn scanline: advance the 4-bit mode-line row
    // counter and decide whether the next scanline fetches a new display
    // list command (AHRM 4.7).  Exit lines use the VSCROL comparison
    // latched at cycle 108.
    function evaluateModeLineEnd(ctx) {
      const io = ctx.ioData;
      const currentLine = io.video.currentDisplayLine;

      if (currentLine < FIRST_VISIBLE_LINE || currentLine > LAST_VISIBLE_LINE)
        {return;}
      // Only evaluate while a fetched mode line is in progress.
      if (io.nextDisplayListLine <= currentLine) return;
      // JVB waits for vertical blank regardless of its height.
      if (
        (io.currentDisplayListCommand & ANTIC_CMD_MASK_DLI_JMP) ===
        ANTIC_JVB_INSTRUCTION
      )
        {return;}

      const ended = io.modeLineScrollExit
        ? io.modeLineEndsThisLine
        : io.modeLineRowCounter === io.modeLineEndRow;

      if (ended) {
        io.nextDisplayListLine = currentLine + 1;
      } else {
        io.modeLineRowCounter = (io.modeLineRowCounter + 1) & 0x0f;
        if (io.nextDisplayListLine === currentLine + 1) {
          io.nextDisplayListLine = currentLine + 2;
        }
      }
    }

    function advanceScanline(ctx) {
      const io = ctx.ioData;
      const ram = ctx.ram;

      io.video.currentDisplayLine++;

      if (io.video.currentDisplayLine === LAST_VISIBLE_LINE + 1) {
        io.dliCycle = CYCLE_NEVER;
        // NMIST DLI is cleared at start of VBL.
        ram[IO_NMIRES_NMIST] &= ~NMI_DLI;
      }

      if (io.video.currentDisplayLine >= LINES_PER_SCREEN) {
        io.video.currentDisplayLine = 0;
        io.nextDisplayListLine = 8;
        // Only IR bit 6 is cleared across vertical blank (AHRM 4.6), so
        // the VS bit of the last mode line still counts for region entry.
        io.currentDisplayListCommand &= ~ANTIC_LMS_BIT & 0xff;
        io.modeLineRowCounter = 0;
        io.modeLineEndRow = 0;
        io.modeLineScrollExit = false;
        io.modeLineExitDli = false;
        io.modeLineEndsThisLine = false;
      }

      ram[IO_VCOUNT] = (io.video.currentDisplayLine >> 1) & 0xff;

      // Replayed JVB+DLI ($C1) issues one DLI per scanline until VBL.
      if (
        (io.currentDisplayListCommand & ANTIC_CMD_MASK_JVB_DLI) === ANTIC_JVB_DLI_INSTRUCTION &&
        io.video.currentDisplayLine >= FIRST_VISIBLE_LINE &&
        io.video.currentDisplayLine <= LAST_VISIBLE_LINE
      ) {
        io.dliCycle = io.displayListFetchCycle + DLI_HORIZONTAL_OFFSET;
      }

      if (io.video.currentDisplayLine === LAST_VISIBLE_LINE + 1) {
        // VBI NMIST latches at cycle 7 of scan line 248; the NMI itself
        // fires at cycle 8, gated by the same NMIEN deadlines as the DLI
        // (AHRM 4.8). io.displayListFetchCycle already points at line 248.
        io.vbiCycle = io.displayListFetchCycle + DLI_HORIZONTAL_OFFSET;
      }
    }

    function ioCycleTimedEvent(ctx) {
      const io = ctx.ioData;
      const ram = ctx.ram;

      if (!io.inDrawLine && ctx.cycleCounter >= io.displayListFetchCycle) {
        if (io.video.currentDisplayLine === 0) {
          io.clock = io.displayListFetchCycle;
        }
        io.drawLine.refreshDmaPending = 0;
        io.drawLine.displayListInstructionDmaPending = 0;
        io.drawLine.displayListAddressDmaRemaining = 0;
        resetNmiTiming(ctx);
        io.inDrawLine = true;
        cycleTimedEventUpdate(ctx);

        try {
          drawLine(ctx);
          io.firstRowScanline = false;
          evaluateModeLineEnd(ctx);
          io.displayListFetchCycle += CYCLES_PER_LINE;
          advanceScanline(ctx);
        } finally {
          io.inDrawLine = false;
        }

        // Everything up to the end of the line has been handled in it.
        cycleTimedEventUpdate(ctx);
        return;
      }

      const masterEff = currentCycle(ctx);
      const beamEff = io.clock;

      if (beamEff >= io.dliCycle) {
        // NMIST is set at cycle 7 unconditionally (AHRM 4.8)
        ram[IO_NMIRES_NMIST] &= ~NMI_VBI;
        ram[IO_NMIRES_NMIST] |= NMI_DLI;

        if (beamEff > io.dliCycle) {
          // NMI fires at cycle 8 (one cycle after NMIST at cycle 7)
          const dliTiming = currentLineNmiState(io, NMI_DLI);
          if (dliTiming.enabled) {
            if (dliTiming.delayOneCycle && beamEff === io.dliCycle + 1) {
              io.nmiTiming.enabledOnCycle7Mask &= ~NMI_DLI;
              io.dliCycle = beamEff; // reschedule: NMI fires at beamEff+1
            } else {
              CPU.nmi(ctx);
              io.dliCycle = CYCLE_NEVER;
            }
          } else {
            io.dliCycle = CYCLE_NEVER;
          }
        }
      }

      if (beamEff >= io.vbiCycle) {
        // NMIST is set at cycle 7 unconditionally (AHRM 4.8)
        ram[IO_NMIRES_NMIST] &= ~NMI_DLI;
        ram[IO_NMIRES_NMIST] |= NMI_VBI;

        if (beamEff > io.vbiCycle) {
          // NMI fires at cycle 8 (one cycle after NMIST at cycle 7)
          const vbiTiming = currentLineNmiState(io, NMI_VBI);
          if (vbiTiming.enabled) {
            if (vbiTiming.delayOneCycle && beamEff === io.vbiCycle + 1) {
              io.nmiTiming.enabledOnCycle7Mask &= ~NMI_VBI;
              io.vbiCycle = beamEff; // reschedule: NMI fires at beamEff+1
            } else {
              CPU.nmi(ctx);
              io.vbiCycle = CYCLE_NEVER;
            }
          } else {
            io.vbiCycle = CYCLE_NEVER;
          }
        }
      }

      // Clear each deadline before its handler runs, so a handler can
      // schedule the next event (the next SIO byte, the next shift).
      if (masterEff >= io.serialOutputTransmissionDoneCycle) {
        io.serialOutputTransmissionDoneCycle = CYCLE_NEVER;
        setSerialOutputIdle(ctx, true);
      }

      if (masterEff >= io.serialOutputNeedDataCycle) {
        io.serialOutputNeedDataCycle = CYCLE_NEVER;
        raisePokeyIrq(ctx, IRQ_SERIAL_OUTPUT_DATA_NEEDED);
      }

      if (masterEff >= io.serialInputDataReadyCycle) {
        pokey.serialInputSync(ctx);
      }

      if (masterEff >= io.pokeyTimerCycle) pokey.sync(ctx, masterEff);

      cycleTimedEventUpdate(ctx);
    }

    return {
      clockAction: clockAction,
      ioCycleTimedEvent: ioCycleTimedEvent,
    };
  }

  window.A8EAntic = {
    createApi: createApi,
  };
})();
