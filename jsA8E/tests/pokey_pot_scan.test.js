/* global console, require */

const assert = require("node:assert/strict");
const { loadMachine, resetMachine } = require("./core_machine.js");

const IO_AUDF1_POT0 = 0xd200;
const IO_AUDCTL_ALLPOT = 0xd208;
// The slow scan counts on the 15 kHz clock, 81 + 114n cycles after
// initialization mode ends (AHRM 5.2, 5.9).
const FIRST_COUNT = 81;
const CYCLES_PER_LINE = 114;

const machine = loadMachine();
const ctx = machine.ctx;
const pokey = machine.pokey;

// Leaves initialization mode on cycle 0 with a scan mode in SKCTL.
function reset(skctl) {
  resetMachine(machine);
  ctx.ioData.inDrawLine = false;
  pokey.skctlWrite(ctx, skctl);
}

function testSlowScanUsesScanlineRateAndRunsToCompletion() {
  reset(0x03);
  ctx.ioData.pokeyPotValues.fill(1);
  pokey.potStartScan(ctx);

  ctx.cycleCounter = FIRST_COUNT - 1;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 0);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0xff);

  ctx.cycleCounter = FIRST_COUNT;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 1);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0x00);
  assert.equal(ctx.ioData.pokeyPotScanActive, true);

  ctx.cycleCounter = FIRST_COUNT + CYCLES_PER_LINE * 227;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ioData.pokeyPotCounter, 228);
  assert.equal(ctx.ioData.pokeyPotScanActive, true);

  ctx.cycleCounter = FIRST_COUNT + CYCLES_PER_LINE * 227 + 1;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ioData.pokeyPotScanActive, false);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0x00);
}

function testFastScanUsesMachineClockAndEndsAt229() {
  reset(0x07);
  pokey.potStartScan(ctx);

  ctx.cycleCounter = 228;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 228);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0xff);
  assert.equal(ctx.ioData.pokeyPotScanActive, true);

  ctx.cycleCounter = 229;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 229);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0xff);
  assert.equal(ctx.ioData.pokeyPotScanActive, true);

  ctx.cycleCounter = 230;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 229);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0x00);
  assert.equal(ctx.ioData.pokeyPotScanActive, false);
}

function testSkctlModeChangesDoNotRetroactivelyRescaleElapsedTime() {
  reset(0x03);
  pokey.potStartScan(ctx);

  ctx.cycleCounter = 57;
  pokey.skctlWrite(ctx, 0x07);

  ctx.cycleCounter = 58;
  pokey.potUpdate(ctx);
  assert.equal(ctx.ioData.pokeyPotCounter, 1);
  assert.equal(ctx.ram[IO_AUDF1_POT0], 1);
  assert.equal(ctx.ram[IO_AUDCTL_ALLPOT], 0xff);
}

function main() {
  testSlowScanUsesScanlineRateAndRunsToCompletion();
  testFastScanUsesMachineClockAndEndsAt229();
  testSkctlModeChangesDoNotRetroactivelyRescaleElapsedTime();
  console.log("pokey_pot_scan.test.js passed");
}

try {
  main();
} catch (err) {
  console.error(err && err.stack ? err.stack : err);
  process.exit(1);
}
