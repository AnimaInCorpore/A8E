/* global console, require */

// AHRM 4.7 / 4.8 vertical-scrolling timing:
// - the 4-bit mode-line row counter wraps, so region entries with VSCROL
//   above the natural end row extend the mode line (GTIA 9++),
// - the line ending a scrolled region follows the live VSCROL value
//   (deadline cycle 108),
// - a VSCROL write affects the exit-line DLI only through cycle 5.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, runScanline, step } = require("./core_machine");

const machine = loadMachine({ clock: function () {} });
const ctx = machine.ctx;
const { CYCLE_NEVER, IO_DMACTL, IO_VSCROL } = machine.hw;

function testVscrolEntryWrapExtendsModeLine() {
  ctx.sram[IO_DMACTL] = 0x22;
  ctx.sram[IO_VSCROL] = 13;
  ctx.ioData.currentDisplayListCommand = 0x02; // previous line: no VSCROL
  ctx.ioData.video.currentDisplayLine = 100;
  ctx.ioData.nextDisplayListLine = 100;
  ctx.ioData.displayListAddress = 0x0600;
  ctx.ram[0x0600] = 0x2f; // mode F with the VSCROL bit set

  runScanline(machine);

  assert.equal(
    ctx.ioData.nextDisplayListLine,
    104,
    "mode F entered with VSCROL=13 must span 4 scanlines (rows 13,14,15,0)",
  );
  assert.equal(ctx.ioData.modeLineRowCounter, 14);

  runScanline(machine); // row 14 -> 15
  runScanline(machine); // row 15 -> 0
  runScanline(machine); // row 0 matches the end row

  assert.equal(ctx.ioData.nextDisplayListLine, 104);
  assert.equal(ctx.ioData.video.currentDisplayLine, 104);
}

function testVscrolExitLineFollowsLiveVscrol() {
  ctx.sram[IO_DMACTL] = 0x22;
  ctx.sram[IO_VSCROL] = 2;
  ctx.ioData.currentDisplayListCommand = 0x22; // previous line: VSCROL set
  ctx.ioData.video.currentDisplayLine = 100;
  ctx.ioData.nextDisplayListLine = 100;
  ctx.ioData.displayListAddress = 0x0600;
  ctx.ram[0x0600] = 0x02; // mode 2 without the VSCROL bit

  runScanline(machine);

  assert.equal(ctx.ioData.modeLineScrollExit, true);
  assert.equal(
    ctx.ioData.nextDisplayListLine,
    103,
    "exit line with VSCROL=2 should predict 3 rows",
  );
  assert.equal(ctx.ioData.modeLineRowCounter, 1);

  // The row counter is 1 now, so this write ends the mode line early.
  ctx.sram[IO_VSCROL] = 1;
  runScanline(machine);

  assert.equal(
    ctx.ioData.nextDisplayListLine,
    102,
    "a matching VSCROL must end the exit line after this scanline",
  );
}

// Puts the beam into the last mode line of a scrolled region, on row 3.
function prepareExitLine(vscrol) {
  const io = ctx.ioData;
  io.nextDisplayListLine = io.video.currentDisplayLine + 1;
  io.modeLineScrollExit = true;
  io.modeLineRowCounter = 3;
  ctx.sram[IO_VSCROL] = vscrol;
}

function testExitDliArmedAtCycle6OnMatchingRow() {
  prepareExitLine(3);
  ctx.ioData.modeLineExitDli = true;

  step(machine, 6); // cycles 0-5
  assert.equal(
    ctx.ioData.dliCycle,
    CYCLE_NEVER,
    "exit DLI must not be armed before cycle 6",
  );

  step(machine, 1); // cycle 6
  assert.equal(
    ctx.ioData.dliCycle,
    7,
    "matching VSCROL should arm the exit-line DLI for cycle 7",
  );
}

function testExitDliIgnoresVscrolWrittenAfterCycle5() {
  prepareExitLine(0); // mismatched through the cycle-5 deadline
  ctx.ioData.modeLineExitDli = true;

  step(machine, 7); // cycles 0-6
  assert.equal(ctx.ioData.dliCycle, CYCLE_NEVER);

  ctx.sram[IO_VSCROL] = 3; // too late for the DLI...
  step(machine, 103); // ...but before the cycle-108 deadline

  assert.equal(
    ctx.ioData.dliCycle,
    CYCLE_NEVER,
    "a VSCROL write after cycle 5 must not arm the exit-line DLI",
  );
  assert.equal(
    ctx.ioData.modeLineEndsThisLine,
    true,
    "a VSCROL write before cycle 108 must still end the exit line",
  );
}

function testExitEndLatchIgnoresVscrolWrittenAfterCycle108() {
  prepareExitLine(0);

  // The comparison latches at the top of the cycle-109 action, so a write
  // during the cycle-108 CPU slot still counts; step past the latch first.
  step(machine, 110); // cycles 0-109 (latch sees VSCROL=0)
  ctx.sram[IO_VSCROL] = 3; // past the cycle-108 deadline
  step(machine, 4); // through end of line

  assert.equal(
    ctx.ioData.modeLineEndsThisLine,
    false,
    "a VSCROL write after cycle 108 must not end the current scanline",
  );
}

for (const test of [
  testVscrolEntryWrapExtendsModeLine,
  testVscrolExitLineFollowsLiveVscrol,
  testExitDliArmedAtCycle6OnMatchingRow,
  testExitDliIgnoresVscrolWrittenAfterCycle5,
  testExitEndLatchIgnoresVscrolWrittenAfterCycle108,
]) {
  resetMachine(machine);
  test();
}
console.log("antic_vscrol_timing tests passed");
