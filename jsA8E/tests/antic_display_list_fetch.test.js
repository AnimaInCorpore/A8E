/* global console, require */

// AHRM 4.6 display list fetch:
// - only LMS on modes 2-F and jumps fetch an address (blank lines $40-$70
//   use bit 6 as part of the line count),
// - a jump is one blank line regardless of bits 4-5,
// - jump address bytes wrap within the 1K display list block,
// - without display list DMA the last instruction repeats,
// - a jump stretched by a scrolled region loads a target on every line,
// - only IR bit 6 is cleared across vertical blank.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, runScanline, step } = require("./core_machine");

// Runs one cycle and tells whether ANTIC took the bus.
function dmaStep(machine) {
  const before = machine.ctx.cycleCounter;
  step(machine, 1);
  return machine.ctx.cycleCounter - before;
}

// Puts the beam at the start of line 100, where a new instruction is due.
function prepare(machine, listAddress, bytes) {
  const { ctx, hw } = machine;
  resetMachine(machine);
  ctx.sram[hw.IO_DMACTL] = 0x22;
  ctx.ioData.currentDisplayListCommand = 0x02;
  ctx.ioData.video.currentDisplayLine = 100;
  ctx.ioData.nextDisplayListLine = 100;
  ctx.ioData.displayListAddress = listAddress;
  ctx.ram.set(bytes, listAddress);
}

function testBlankLinesSkipAddressDma(machine) {
  const cases = [
    [0x40, 0],
    [0x50, 0],
    [0x60, 0],
    [0x70, 0],
    [0x42, 1],
    [0x01, 1],
  ];
  for (const [command, expected] of cases) {
    const label = "$" + command.toString(16) + " DMA on cycle ";
    prepare(machine, 0x0600, [command]);
    const dma = [];
    for (let cycle = 0; cycle < 8; cycle++) dma.push(dmaStep(machine));
    assert.equal(dma[1], 1, label + 1);
    assert.equal(dma[6], expected, label + 6);
    assert.equal(dma[7], expected, label + 7);
  }
  prepare(machine, 0x0600, [0x70]);
  step(machine, 2);
  assert.equal(machine.ctx.ioData.nextDisplayListLine, 108, "$70 is 8 blank lines");
}

function testJumpIsOneBlankLine(machine) {
  for (const command of [0x01, 0x11, 0x21, 0x31]) {
    const label = "jump $" + command.toString(16);
    prepare(machine, 0x0600, [command, 0x00, 0x07]);
    step(machine, 8);
    assert.equal(machine.ctx.ioData.nextDisplayListLine, 101, label + " lasts one line");
    assert.equal(machine.ctx.ioData.displayListAddress, 0x0700, label + " target");
  }
}

function testJumpAddressWrapsWithin1K(machine) {
  prepare(machine, 0x07fe, [0x01, 0x34]);
  machine.ctx.ram[0x0400] = 0x12; // wrapped high byte
  machine.ctx.ram[0x0800] = 0x99; // unwrapped high byte
  step(machine, 8);
  assert.equal(machine.ctx.ioData.displayListAddress, 0x1234);
}

function testDisplayListDmaOffRepeatsInstruction(machine) {
  const { ctx, hw } = machine;
  prepare(machine, 0x0600, [0x70]);
  ctx.sram[hw.IO_DMACTL] = 0x02;
  ctx.ioData.currentDisplayListCommand = 0x4e;
  ctx.ioData.displayMemoryAddress = 0x2000;
  runScanline(machine);
  assert.equal(ctx.ioData.currentDisplayListCommand, 0x4e, "the instruction repeats");
  assert.equal(ctx.ioData.displayListAddress, 0x0600, "the list pointer stays");
  assert.equal(ctx.ioData.displayMemoryAddress, 0x2028, "the LMS is not executed again");
  assert.equal(ctx.ioData.nextDisplayListLine, 101);

  // DMACTL written on cycle 0 is too late for the instruction on cycle 1.
  prepare(machine, 0x0600, [0x70]);
  ctx.sram[hw.IO_DMACTL] = 0x02;
  ctx.ioData.currentDisplayListCommand = 0x0e;
  step(machine, 1);
  ctx.sram[hw.IO_DMACTL] = 0x22;
  step(machine, 1);
  assert.equal(ctx.ioData.currentDisplayListCommand, 0x0e);
}

function testExtendedJumpFetchesTargetPerLine(machine) {
  const { ctx } = machine;
  prepare(machine, 0x0700, [0x34, 0x12]);
  ctx.ioData.currentDisplayListCommand = 0x01;
  ctx.ioData.nextDisplayListLine = 102;
  runScanline(machine);
  assert.equal(ctx.ioData.displayListAddress, 0x1234);
}

function testIrBit6ClearedAcrossVbl(machine) {
  const { ctx, hw } = machine;
  resetMachine(machine);
  ctx.sram[hw.IO_DMACTL] = 0x22;
  ctx.sram[hw.IO_VSCROL] = 5;
  ctx.ioData.currentDisplayListCommand = 0xe2; // VS line before VBL
  ctx.ioData.video.currentDisplayLine = 311;
  ctx.ioData.displayListAddress = 0x0600;
  ctx.ram[0x0600] = 0x22; // first line of the frame is VS too
  runScanline(machine);
  assert.equal(ctx.ioData.currentDisplayListCommand, 0xa2);
  while (ctx.ioData.video.currentDisplayLine <= 8) runScanline(machine);
  // No region entry: a full 8-row mode 2 line.
  assert.equal(ctx.ioData.nextDisplayListLine, 16);
}

const machine = loadMachine({ clock: function () {} });
testBlankLinesSkipAddressDma(machine);
testJumpIsOneBlankLine(machine);
testJumpAddressWrapsWithin1K(machine);
testDisplayListDmaOffRepeatsInstruction(machine);
testExtendedJumpFetchesTargetPerLine(machine);
testIrBit6ClearedAcrossVbl(machine);
console.log("antic_display_list_fetch tests passed");
