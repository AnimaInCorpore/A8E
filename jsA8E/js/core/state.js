(function () {
  "use strict";

  function createApi(cfg) {
    const CPU = cfg.CPU;
    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const IO_INIT_VALUES = cfg.IO_INIT_VALUES;
    const ioRegisterAddress = cfg.ioRegisterAddress;

    // Canonical register addresses, as offsets into the $D000-$D7FF I/O area.
    const IO_REGISTER_FLAGS = new Uint8Array(0x800);
    for (let i = 0; i < IO_INIT_VALUES.length; i++) {
      IO_REGISTER_FLAGS[IO_INIT_VALUES[i].addr - 0xd000] = 1;
    }

    function makeIoData(video) {
      const potValues = new Uint8Array(8);
      for (let p = 0; p < 8; p++) potValues[p] = 229;
      return {
        video: {
          currentDisplayLine: 0,
        },
        displayListFetchCycle: 0,
        clock: 0,
        inDrawLine: false,
        dliCycle: CYCLE_NEVER,
        vbiCycle: CYCLE_NEVER,
        serialOutputNeedDataCycle: CYCLE_NEVER,
        serialOutputTransmissionDoneCycle: CYCLE_NEVER,
        serialInputDataReadyCycle: CYCLE_NEVER,
        pokeyTimerCycle: CYCLE_NEVER, // next timer underflow with an enabled IRQ
        // PIA shadow ports (for output mode)
        valuePortA: 0, // DDRA
        valuePortB: 0, // DDRB
        outputPortB: 0, // ORB; sram[IO_PORTB] holds the port B pin levels
        // Extended memory (io.js createExtendedMemory) and the view ANTIC
        // reads at $4000-$7FFF when it differs from the CPU view.
        extendedMemory: null,
        anticWindow: null,
        // SIO state (ported from Pokey.c)
        sioBuffer: new Uint8Array(1024),
        sioOutIndex: 0, // bytes of the command or data frame so far
        sioDataPhase: false, // a write, put or verify waits for its data frame
        sioPendingDevice: 0,
        sioPendingCmd: 0,
        sioPendingSector: 0,
        sioPendingBytes: 0,
        sioInIndex: 0,
        sioInSize: 0,
        sioInShifting: false, // between start and stop bit
        sioInNextCycle: CYCLE_NEVER, // next start or stop bit
        // POKEY timers and audio circuits; the registers stay in sram
        // (pokey.js, AHRM 5.2-5.5).
        pokey: {
          channels: [0, 1, 2, 3].map(function () {
            return {
              fire: CYCLE_NEVER, // cycle at which IRQST shows the next underflow
              reload: 0, // cycle of the last forced reload
              count: 1, // clock pulses to go when the timer last (re)started
              output: 0, // noise/tone flip-flop
            };
          }),
          highPass: [1, 1], // high-pass flip-flops of channels 1 and 2
          clockStart: CYCLE_NEVER, // cycle at which initialization mode ended
          lastCycle: 0, // timers and audio are up to date to here
          receiving: false, // the serial input shift register is busy
        },
        // POKEY pot scan (POT0..POT7 / ALLPOT).
        pokeyPotValues: potValues,
        pokeyPotLatched: new Uint8Array(8),
        pokeyPotScanLastCycle: 0,
        pokeyPotScanTerminalCycle: CYCLE_NEVER,
        pokeyPotCounter: 0,
        pokeyPotScanActive: false,
        // Raw trigger inputs (1=released, 0=pressed) and GTIA-latched view.
        // TRIG3 is the cartridge sense line: 0 without a cartridge (AHRM 2.8).
        trigPhysical: new Uint8Array([1, 1, 1, 0]),
        trigLatched: new Uint8Array([1, 1, 1, 0]),
        currentDisplayListCommand: 0,
        nextDisplayListLine: 8,
        displayListAddress: 0,
        displayMemoryAddress: 0,
        firstRowScanline: false,
        // AHRM 4.7: 4-bit mode-line row (delta) counter state.
        modeLineRowCounter: 0,
        modeLineEndRow: 0,
        modeLineScrollExit: false,
        modeLineExitDli: false,
        modeLineEndsThisLine: false,
        nmiTiming: {
          enabledByCycle7: 0,
          enabledByCycle8: 0,
          enabledOnCycle7Mask: 0,
        },
        // CPU cycle + 1 of the last WSYNC read; marks RMW writes (AHRM 4.9).
        wsyncReadMark: 0,
        chbaseTiming: {
          rawValue: 0,
          activeValue: 0,
          pendingValue: 0,
          pendingClock: -1,
          initialized: false,
        },
        // ANTIC's state within a scan line (AHRM 4.11-4.14)
        drawLine: {
          refreshDmaPending: 0,
          displayListInstructionDmaPending: 0,
          displayListAddressDmaRemaining: 0,
          displayListDma: false, // DMACTL bit 5 as of the start of the line
          pmgDmactl: 0, // DMACTL one cycle ago, for the P/M DMA
          dmaClock: 0, // ring that times the playfield fetches
          lineBufferIndex: 0,
          playfieldLineBuffer: new Uint8Array(48),
          nameBit7: 0,
          names: new Uint8Array(8), // names waiting for their character data fetch
          graphics: new Uint8Array(8), // fetched bytes waiting for the shift register
          codes: new Uint16Array(8), // and the ANx codes of their pixel values
          shiftClock: 0, // ring that times the pixels
          shiftRegister: 0,
          shiftCodes: 0,
          delayedCode: 0, // last ANx code, for HSCROL bit 0
          anCodes: new Uint8Array(4), // ANx codes of the last four color clocks
        },
        // GTIA's display pipeline (AHRM 6.5, 6.10)
        gtiaOutput: {
          hires: false,
          priorHistory: new Uint8Array(2), // PRIOR one and two cycles ago
          positionsAndSizes: new Uint8Array(13), // HPOSP0 to SIZEM one cycle ago
          shift: new Uint8Array(8), // P0-P3, then M0-M3
          shiftState: new Uint8Array(8),
          objects: new Uint8Array(2), // objects on the next two color clocks
        },
        // Key matrix (AHRM 5.8): 0 for a key that is up, else its Shift and
        // Control bits (6 and 7) and bit 0.
        keyMatrix: new Uint8Array(64),
        pressedKey: -1, // the key POKEY has registered, or -1
        shiftKeyDown: false,
        // Shim from the C version: optionally force OPTION held during the OS boot check
        // (disables BASIC without requiring a key press timing window).
        optionOnStart: false,
        sioTurbo: true,
        deviceSlots: new Int16Array([-1, -1, -1, -1, -1, -1, -1, -1]),
        diskImages: [],
        basicRom: null,
        osRom: null,
        selfTestRom: null,
        floatingPointRom: null,
        pokeyAudio: null,
        videoOut: video,
      };
    }

    // The machine cycle of the current register access or event: the beam
    // clock while a line is being drawn, else the CPU's own counter.
    function currentCycle(ctx) {
      const io = ctx.ioData;
      return io.inDrawLine ? io.clock : ctx.cycleCounter;
    }

    function cycleTimedEventUpdate(ctx) {
      const io = ctx.ioData;
      let beamNext = CYCLE_NEVER;
      let masterNext = CYCLE_NEVER;

      if (!io.inDrawLine && io.displayListFetchCycle < masterNext) {
        masterNext = io.displayListFetchCycle;
      }
      if (io.dliCycle < beamNext) beamNext = io.dliCycle;
      if (io.vbiCycle < beamNext) beamNext = io.vbiCycle;

      if (io.serialOutputTransmissionDoneCycle < masterNext) {
        masterNext = io.serialOutputTransmissionDoneCycle;
      }
      if (io.serialOutputNeedDataCycle < masterNext) {
        masterNext = io.serialOutputNeedDataCycle;
      }
      if (io.serialInputDataReadyCycle < masterNext) {
        masterNext = io.serialInputDataReadyCycle;
      }
      if (io.pokeyTimerCycle < masterNext) masterNext = io.pokeyTimerCycle;

      ctx.ioBeamTimedEventCycle = beamNext;
      ctx.ioMasterTimedEventCycle = masterNext;
      ctx.ioCycleTimedEventCycle = masterNext;
    }

    function initHardwareDefaults(ctx) {
      for (let i = 0; i < IO_INIT_VALUES.length; i++) {
        const e = IO_INIT_VALUES[i];
        ctx.sram[e.addr] = e.write & 0xff;
        ctx.ram[e.addr] = e.read & 0xff;
      }
    }

    function installIoHandlers(ctx, ioAccess) {
      if (!ioAccess) throw new Error("A8EState: missing ioAccess");
      for (let address = 0xd000; address < 0xd800; address++) {
        if (IO_REGISTER_FLAGS[ioRegisterAddress(address) - 0xd000]) {
          // Every mirror of a register shares its handler.
          CPU.setIo(ctx, address, ioAccess);
        } else {
          // Undecoded addresses read $FF from the XL's pulled-up data bus
          // (AHRM 2.3); ANTIC and POKEY drive $FF for their unassigned
          // registers (AHRM 4.1, 5.1).
          ctx.ram[address] = 0xff;
        }
      }
    }

    return {
      makeIoData: makeIoData,
      currentCycle: currentCycle,
      cycleTimedEventUpdate: cycleTimedEventUpdate,
      initHardwareDefaults: initHardwareDefaults,
      installIoHandlers: installIoHandlers,
    };
  }

  window.A8EState = {
    createApi: createApi,
  };
})();
