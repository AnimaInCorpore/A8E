/* global __dirname, console, module, require */

// Builds the emulation core from the browser scripts, without the app around
// it, so tests can step the beam and look at registers and pixels.

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const CORE_FILES = [
  "hw.js",
  "cpu_tables.js",
  "cpu.js",
  "state.js",
  "pokey_sio.js",
  "pokey.js",
  "io.js",
  "playfield.js",
  "gtia.js",
  "antic.js",
  "keys.js",
  "input.js",
  "memory.js",
];

function loadScripts() {
  const context = { console: console };
  context.window = context;
  vm.createContext(context);
  for (const file of CORE_FILES) {
    const filename = path.join(__dirname, "..", "js", "core", file);
    vm.runInContext(fs.readFileSync(filename, "utf8"), context, { filename: file });
  }
  return context;
}

// cpuOverrides replaces CPU functions that ANTIC calls, for example clock, to
// keep the CPU off the bus.
function loadMachine(cpuOverrides) {
  const context = loadScripts();
  const hw = context.A8EHw.createApi();
  const CPU = context.A8E6502;
  const state = context.A8EState.createApi(Object.assign({ CPU: CPU }, hw));
  const shared = Object.assign({}, hw, {
    CPU: Object.assign({}, CPU, cpuOverrides),
    Util: {
      fixedAdd: function (value, mask, add) {
        return (value & ~mask) | ((value + add) & mask);
      },
    },
    isHiresMode: context.A8EPlayfield.isHiresMode,
    currentCycle: state.currentCycle,
    cycleTimedEventUpdate: state.cycleTimedEventUpdate,
    raisePokeyIrq: function (ctx, mask) {
      io.raisePokeyIrq(ctx, mask);
    },
    setSerialOutputIdle: function (ctx, idle) {
      io.setSerialOutputIdle(ctx, idle);
    },
  });
  const pokey = context.A8EPokeyAudio.createApi(shared);
  const io = context.A8EIo.createApi(
    Object.assign({}, shared, {
      pokey: pokey,
    }),
  );
  const antic = context.A8EAntic.createApi(
    Object.assign({}, shared, {
      anticRead: io.anticRead,
      drawGtiaCycle: context.A8EGtia.createApi(shared).drawCycle,
      pokey: pokey,
    }),
  );

  const ctx = CPU.makeContext();
  ctx.ioCycleTimedEventFunction = antic.ioCycleTimedEvent;
  const machine = { context: context, CPU: CPU, hw: hw, state: state, io: io, pokey: pokey, antic: antic, ctx: ctx };
  resetMachine(machine);
  return machine;
}

// Clears memory and registers. The beam stands on cycle 0 of scan line 8, the
// first visible one, with all DMA and interrupts off.
function resetMachine(machine) {
  const { ctx, hw, state } = machine;
  const pixels = new Uint8Array(hw.PIXELS_PER_LINE * hw.LINES_PER_SCREEN);

  ctx.ioData = state.makeIoData({ pixels: pixels });
  state.installIoHandlers(ctx, machine.io.ioAccess);
  ctx.ram.fill(0);
  ctx.sram.fill(0);
  machine.CPU.reset(ctx);
  ctx.irqPending = ctx.irqDetected = 0;
  ctx.nmiPending = ctx.nmiDetected = 0;
  ctx.cycleCounter = 0;
  ctx.ioData.inDrawLine = true;
  ctx.ioData.video.currentDisplayLine = hw.FIRST_VISIBLE_LINE;
  ctx.ioData.nextDisplayListLine = hw.FIRST_VISIBLE_LINE;
  state.cycleTimedEventUpdate(ctx);
}

function step(machine, cycles) {
  for (let i = 0; i < cycles; i++) machine.antic.clockAction(machine.ctx);
}

// Runs one whole scan line, including the bookkeeping at its end.
function runScanline(machine) {
  const { antic, ctx } = machine;
  ctx.ioData.inDrawLine = false;
  ctx.cycleCounter = ctx.ioData.displayListFetchCycle;
  antic.ioCycleTimedEvent(ctx);
}

module.exports = {
  loadMachine: loadMachine,
  resetMachine: resetMachine,
  runScanline: runScanline,
  step: step,
};
