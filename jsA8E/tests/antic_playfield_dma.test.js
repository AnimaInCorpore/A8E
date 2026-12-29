/* global console, require */

// AHRM 4.4, 4.10-4.14: the cycles on which ANTIC fetches the playfield, where
// the data comes from and how the memory scan counter moves. Mirrors
// antic_dma_probe.c.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, step } = require("./core_machine");

const machine = loadMachine({ clock: function () {} }); // keeps the CPU off the bus
const { ctx } = machine;
const { CYCLES_PER_LINE, IO_CHACTL, IO_CHBASE, IO_DMACTL, IO_HSCROL, IO_VCOUNT } = machine.hw;

// Prepares a scan line of a mode line; firstRow selects its first scan line.
function prepareModeLine(instruction, dmactl, hscrol, firstRow) {
  resetMachine(machine);
  const io = ctx.ioData;
  ctx.sram[IO_DMACTL] = dmactl;
  ctx.sram[IO_HSCROL] = hscrol;
  io.video.currentDisplayLine = 10;
  io.nextDisplayListLine = 12;
  io.currentDisplayListCommand = instruction;
  io.displayMemoryAddress = 0x2000;
  io.firstRowScanline = firstRow;
  io.modeLineRowCounter = firstRow ? 0 : 1;
}

// Draws one line and returns the number of DMA cycles on each machine cycle.
function recordDma() {
  const dma = [];
  for (let cycle = 0; cycle < CYCLES_PER_LINE; cycle++) {
    const before = ctx.cycleCounter;
    step(machine, 1);
    dma.push(ctx.cycleCounter - before);
  }
  return dma;
}

function testPlayfieldDmaSlots() {
  // HSCROL widens the fetch by one level and delays it by one cycle for every
  // two color clocks.
  const cases = [
    // instruction, DMACTL, HSCROL, first row, first fetch, distance, fetches
    [0x0e, 0x22, 0, true, 20, 2, 40],
    [0x0a, 0x22, 0, true, 20, 4, 20],
    [0x08, 0x22, 0, true, 20, 8, 10],
    [0x0e, 0x21, 0, true, 28, 2, 32],
    [0x0f, 0x23, 0, true, 12, 2, 47], // the 48th fetch on cycle 106 is virtual
    [0x1e, 0x21, 0, true, 20, 2, 40],
    [0x1e, 0x21, 5, true, 22, 2, 40],
    [0x1e, 0x22, 0, true, 12, 2, 47],
    [0x1e, 0x23, 4, true, 14, 2, 46],
    [0x0e, 0x22, 0, false, 0, 1, 0], // later lines come from the line buffer
    [0x04, 0x22, 0, false, 21, 2, 40], // character data is always fetched
    [0x05, 0x22, 0, false, 21, 2, 40],
    [0x07, 0x22, 0, false, 21, 4, 20],
    [0x02, 0x21, 0, false, 29, 2, 32],
    [0x02, 0x23, 0, false, 13, 2, 47],
  ];
  for (const [instruction, dmactl, hscrol, firstRow, first, distance, count] of cases) {
    const expected = new Array(CYCLES_PER_LINE).fill(0);
    let refreshPending = false;
    for (let i = 0; i < count; i++) expected[first + i * distance] = 1;
    for (let cycle = 0; cycle < CYCLES_PER_LINE; cycle++) {
      // One refresh cycle can wait for a free cycle.
      if (cycle >= 25 && cycle <= 57 && (cycle - 25) % 4 === 0) refreshPending = true;
      if (refreshPending && !expected[cycle]) {
        expected[cycle] = 1;
        refreshPending = false;
      }
    }
    prepareModeLine(instruction, dmactl, hscrol, firstRow);
    assert.deepEqual(
      recordDma(),
      expected,
      "mode $" + instruction.toString(16) + ", DMACTL $" + dmactl.toString(16) + ", HSCROL " + hscrol,
    );
  }
}

function testMemoryScanCounterAdvance() {
  // The counter moves by the fetch width, also when a DMACTL write in mid-line
  // turns the DMA off, but only if the playfield started.
  const cases = [
    // DMACTL, cycle of the change (0: none), new DMACTL, bytes
    [0x22, 0, 0, 40],
    [0x21, 0, 0, 32],
    [0x23, 0, 0, 48],
    [0x22, 60, 0x20, 44], // the wide stop ends it
    [0x22, 10, 0x20, 0],
    [0x21, 60, 0x22, 36],
    [0x22, 16, 0x21, 32], // start moved to the narrow position in time
    [0x22, 17, 0x21, 36], // one cycle later it has already started
    [0x21, 17, 0x22, 0], // the new start position has passed
  ];
  for (const [dmactl, changeCycle, newDmactl, bytes] of cases) {
    prepareModeLine(0x0e, dmactl, 0, true);
    if (changeCycle) {
      step(machine, changeCycle + 1);
      ctx.sram[IO_DMACTL] = newDmactl;
    }
    step(machine, CYCLES_PER_LINE - ctx.ioData.clock);
    assert.equal(
      ctx.ioData.displayMemoryAddress - 0x2000,
      bytes,
      "DMACTL $" + dmactl.toString(16) + " to $" + newDmactl.toString(16) + " on cycle " + changeCycle,
    );
  }

  // The 12-bit counter wraps within its 4K block (AHRM 4.6).
  prepareModeLine(0x0e, 0x22, 0, true);
  ctx.ioData.displayMemoryAddress = 0x2ff0;
  recordDma();
  assert.equal(ctx.ioData.displayMemoryAddress, 0x2018);
}

function testAbnormalDmaFromHscrolChange() {
  // AHRM 4.12: moving HSCROL from 0 to 4 in a mode 8 line makes the stop miss
  // the running slot, so the DMA clock reaches the next line. A blank line
  // clears it.
  prepareModeLine(0x18, 0x21, 0, true);
  step(machine, 61);
  ctx.sram[IO_HSCROL] = 4;
  step(machine, CYCLES_PER_LINE - 61);
  assert.notEqual(ctx.ioData.drawLine.dmaClock, 0, "the DMA clock should keep running");
  ctx.ioData.displayListFetchCycle += CYCLES_PER_LINE;
  ctx.ioData.currentDisplayListCommand = 0x00;
  step(machine, 1);
  assert.equal(ctx.ioData.drawLine.dmaClock, 0, "a blank line should clear the DMA clock");
}

function testVirtualFetchUsesCpuBus() {
  // AHRM 4.14: a fetch after cycle 105 takes no bus cycle and loads the bus
  // activity, or $FF while a refresh cycle holds the bus.
  for (const refresh of [0, 1]) {
    prepareModeLine(0x0e, 0x23, 0, true);
    ctx.cpu.pc = 0x4321;
    ctx.ram[0x4321] = 0x5a;
    ctx.ram.fill(0xa5, 0x2000, 0x2030);
    step(machine, 106);
    ctx.ioData.drawLine.refreshDmaPending = refresh;
    const before = ctx.cycleCounter;
    step(machine, 1);
    assert.equal(ctx.cycleCounter - before, refresh, "bus cycles on cycle 106");
    const lineBuffer = ctx.ioData.drawLine.playfieldLineBuffer;
    assert.equal(lineBuffer[46], 0xa5, "fetch on cycle 104");
    assert.equal(lineBuffer[47], refresh ? 0xff : 0x5a, "fetch on cycle 106");
  }
}

function testCharacterDataAddress() {
  // AHRM 4.4: modes 2-5 use CHBASE bits 2-7 and modes 6-7 bits 1-7; CHACTL
  // bit 2 mirrors the rows; modes 5 and 7 show each glyph row twice.
  const cases = [
    // mode, row counter, CHACTL, address
    [0x02, 0, 0x00, 0xfc00],
    [0x03, 0, 0x00, 0xfc00],
    [0x04, 2, 0x00, 0xfc02],
    [0x05, 3, 0x00, 0xfc01],
    [0x06, 2, 0x04, 0xfe05],
    [0x07, 6, 0x04, 0xfe04],
  ];
  for (const [mode, row, chactl, address] of cases) {
    prepareModeLine(mode, 0x22, 0, false);
    ctx.ioData.modeLineRowCounter = row;
    ctx.sram[IO_CHBASE] = 0xff;
    ctx.sram[IO_CHACTL] = chactl;
    ctx.ram[address] = 0x99;
    step(machine, 22); // the first character data comes on cycle 21
    assert.ok(
      ctx.ioData.drawLine.graphics.includes(0x99),
      "mode " + mode + " row " + row + " should read $" + address.toString(16),
    );
  }
}

function testVcountUpdatesOnCycle111() {
  // AHRM 4.10, with the odd value on the last line of the frame.
  for (const [line, before, on111, after] of [
    [11, 5, 6, 6],
    [311, 155, 156, 0],
  ]) {
    resetMachine(machine);
    ctx.ioData.video.currentDisplayLine = line;
    ctx.ram[IO_VCOUNT] = before;
    step(machine, 111);
    assert.equal(ctx.ram[IO_VCOUNT], before, "line " + line + " before cycle 111");
    step(machine, 1);
    assert.equal(ctx.ram[IO_VCOUNT], on111, "line " + line + " on cycle 111");
    step(machine, 1);
    assert.equal(ctx.ram[IO_VCOUNT], after, "line " + line + " on cycle 112");
  }
}

testPlayfieldDmaSlots();
testMemoryScanCounterAdvance();
testAbnormalDmaFromHscrolChange();
testVirtualFetchUsesCpuBus();
testCharacterDataAddress();
testVcountUpdatesOnCycle111();
console.log("antic_playfield_dma tests passed");
