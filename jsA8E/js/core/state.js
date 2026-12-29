(function () {
  "use strict";

  function createApi(cfg) {
    const CPU = cfg.CPU;
    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const CYCLES_PER_LINE = cfg.CYCLES_PER_LINE;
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
        timer1Cycle: CYCLE_NEVER,
        timer2Cycle: CYCLE_NEVER,
        timer4Cycle: CYCLE_NEVER,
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
        sioOutIndex: 0,
        sioOutPhase: 0, // 0=command frame, 1=data frame (write/put/verify)
        sioDataIndex: 0,
        sioPendingDevice: 0,
        sioPendingCmd: 0,
        sioPendingSector: 0,
        sioPendingBytes: 0,
        sioInIndex: 0,
        sioInSize: 0,
        sioInNextCycle: CYCLE_NEVER, // arrival of the next response byte
        // POKEY polynomial counters behind RANDOM
        pokeyLfsr17: 0x1ffff,
        pokeyLfsr9: 0x1ff,
        pokeyLfsr17LastCycle: 0,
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
        rowDisplayMemoryAddress: 0,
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
        drawLine: {
          displayMemoryAddress: 0,
          bytesPerLine: 0,
          destIndex: 0,
          playfieldDmaStealCount: 0,
          refreshDmaPending: 0,
          displayListInstructionDmaPending: 0,
          displayListAddressDmaRemaining: 0,
          playerMissileClockActive: false,
          playerMissileInterleaved: false,
          pmgFirstVisibleSpan: true,
          playerPmgShift: new Uint8Array(4),
          playerPmgState: new Uint8Array(4),
          missilePmgShift: new Uint8Array(4),
          missilePmgState: new Uint8Array(4),
          playfieldLineBuffer: new Uint8Array(48),
          scheduledPlayfieldDma: new Uint8Array(CYCLES_PER_LINE),
        },
        keyPressCounter: 0,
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
      if (io.timer1Cycle < masterNext) masterNext = io.timer1Cycle;
      if (io.timer2Cycle < masterNext) masterNext = io.timer2Cycle;
      if (io.timer4Cycle < masterNext) masterNext = io.timer4Cycle;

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
      cycleTimedEventUpdate: cycleTimedEventUpdate,
      initHardwareDefaults: initHardwareDefaults,
      installIoHandlers: installIoHandlers,
    };
  }

  window.A8EState = {
    createApi: createApi,
  };
})();
