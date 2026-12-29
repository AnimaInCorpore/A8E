/* global console, require */

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, runScanline } = require("./core_machine");

const cpuLog = { nmiCalls: 0 };
const machine = loadMachine({
  clock: function () {},
  nmi: function () {
    cpuLog.nmiCalls++;
  },
});
const api = machine.antic;
const ctx = machine.ctx;
const { CYCLE_NEVER, CYCLES_PER_LINE, IO_DMACTL, IO_NMIEN, IO_NMIRES_NMIST, NMI_DLI, NMI_VBI } =
  machine.hw;

function testJvbWithDliUsesWaitForVblSemantics() {
  ctx.sram[IO_DMACTL] = 0x20;
  ctx.ioData.video.currentDisplayLine = 20;
  ctx.ioData.nextDisplayListLine = 20;
  ctx.ioData.displayListAddress = 0x0400;
  ctx.ram[0x0400] = 0xc1;
  ctx.ram[0x0401] = 0x34;
  ctx.ram[0x0402] = 0x12;

  runScanline(machine);

  assert.equal(ctx.ioData.currentDisplayListCommand, 0xc1);
  assert.equal(ctx.ioData.displayListAddress, 0x1234);
  assert.equal(ctx.ioData.nextDisplayListLine, 8);
  assert.equal(ctx.ioData.displayListFetchCycle, CYCLES_PER_LINE);
  assert.equal(ctx.ioData.dliCycle, CYCLES_PER_LINE + 7);
}

function testNmistDliPersistsOutsideVblank() {
  ctx.sram[IO_DMACTL] = 0x20;
  ctx.ioData.video.currentDisplayLine = 100;
  ctx.ioData.nextDisplayListLine = 100;
  ctx.ioData.displayListAddress = 0x0500;
  ctx.ram[0x0500] = 0x01;
  ctx.ram[0x0501] = 0x00;
  ctx.ram[0x0502] = 0x04;
  ctx.ram[IO_NMIRES_NMIST] = NMI_DLI;

  runScanline(machine);

  assert.equal(ctx.ioData.video.currentDisplayLine, 101);
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);
}

function testNmistDliClearsAtVblankStart() {
  ctx.sram[IO_DMACTL] = 0x20;
  ctx.ioData.video.currentDisplayLine = 247;
  ctx.ioData.nextDisplayListLine = 247;
  ctx.ioData.displayListAddress = 0x0600;
  ctx.ram[0x0600] = 0x01;
  ctx.ram[0x0601] = 0x00;
  ctx.ram[0x0602] = 0x04;
  ctx.ram[IO_NMIRES_NMIST] = NMI_DLI;

  runScanline(machine);

  assert.equal(ctx.ioData.video.currentDisplayLine, 248);
  assert.equal(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);
}

function testDliNmistAtCycle7NmiAtCycle8() {
  // AHRM 4.8: NMIST is set on cycle 7; NMI is asserted on cycle 8.

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.dliCycle = 7;
  ctx.sram[IO_NMIEN] = NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle8 = NMI_DLI;

  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "NMI should not fire on cycle 7 (NMIST set, but NMI waits for cycle 8)");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0, "NMIST DLI bit should be set at cycle 7");
  assert.equal(ctx.ioData.dliCycle, 7, "dliCycle should remain 7 until NMI fires at cycle 8");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 1, "NMI should fire on cycle 8");
  assert.equal(ctx.ioData.dliCycle, CYCLE_NEVER);
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);
}

function testVbiTriggersAtLine248() {
  // AHRM 4.8: on line 248 the VBI latches NMIST at cycle 7 and fires the
  // NMI at cycle 8, using the same NMIEN gating deadlines as the DLI.

  ctx.sram[IO_DMACTL] = 0x20;
  ctx.sram[IO_NMIEN] = NMI_VBI;
  ctx.ioData.video.currentDisplayLine = 247;
  ctx.ioData.nextDisplayListLine = 247;
  ctx.ioData.displayListAddress = 0x0700;
  ctx.ram[0x0700] = 0x01;
  ctx.ram[0x0701] = 0x00;
  ctx.ram[0x0702] = 0x04;
  ctx.ram[IO_NMIRES_NMIST] = NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_VBI;
  ctx.ioData.nmiTiming.enabledByCycle8 = NMI_VBI;

  runScanline(machine);

  assert.equal(ctx.ioData.video.currentDisplayLine, 248);
  assert.equal(cpuLog.nmiCalls, 0, "VBI must not fire at the 247/248 boundary");
  assert.equal(
    ctx.ioData.vbiCycle,
    ctx.ioData.displayListFetchCycle + 7,
    "VBI deadline should be armed at cycle 7 of line 248",
  );
  assert.equal(
    ctx.ram[IO_NMIRES_NMIST] & NMI_VBI,
    0,
    "NMIST VBI must not latch before cycle 7 of line 248",
  );

  ctx.ioData.clock = ctx.ioData.displayListFetchCycle + 7;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7 (NMIST only)");
  assert.notEqual(
    ctx.ram[IO_NMIRES_NMIST] & NMI_VBI,
    0,
    "NMIST VBI should latch at cycle 7 of line 248",
  );
  assert.equal(
    ctx.ram[IO_NMIRES_NMIST] & NMI_DLI,
    0,
    "NMIST DLI bit should clear when the VBI latches",
  );

  ctx.ioData.clock = ctx.ioData.displayListFetchCycle + 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 1, "VBI should fire at cycle 8 of line 248");
  assert.equal(ctx.ioData.vbiCycle, CYCLE_NEVER);
}

function testVbiCycle7EnableDelaysByOneCycle() {
  // AHRM 4.8: NMIEN enabled exactly on cycle 7 delays the VBI NMI by one
  // cycle, mirroring the DLI behavior.

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.vbiCycle = 7;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_VBI;
  ctx.ioData.nmiTiming.enabledByCycle8 = NMI_VBI;
  ctx.ioData.nmiTiming.enabledOnCycle7Mask = NMI_VBI;

  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7 (NMIST only)");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_VBI, 0, "NMIST VBI set at cycle 7");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "cycle-7 enable should delay VBI NMI to cycle 9");
  assert.equal(ctx.ioData.vbiCycle, 8, "VBI rescheduled so NMI fires at cycle 9");

  ctx.ioData.clock = 9;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 1, "delayed VBI NMI should fire on cycle 9");
  assert.equal(ctx.ioData.vbiCycle, CYCLE_NEVER);
}

function testVbiCycle8DisableSuppressesCurrentLine() {
  // AHRM 4.8: NMIEN disabled on cycle 8 suppresses the VBI NMI even though
  // NMIST already latched at cycle 7.

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.vbiCycle = 7;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_VBI;
  ctx.ioData.nmiTiming.enabledByCycle8 = 0;
  ctx.ioData.nmiTiming.enabledOnCycle7Mask = 0;

  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_VBI, 0, "NMIST VBI set at cycle 7");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "cycle-8 disable should suppress the VBI NMI");
  assert.equal(ctx.ioData.vbiCycle, CYCLE_NEVER);
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_VBI, 0, "NMIST VBI status stays latched");
}

function testCycle7EnableDelaysDliByOneCycle() {
  // AHRM 4.8: NMIEN enabled exactly on cycle 7 delays the NMI by one cycle.
  // With dliCycle=7: NMIST set at cycle 7, NMI would fire at cycle 8.
  // But enabledOnCycle7Mask causes the NMI-fire phase to be delayed from
  // cycle 8 to cycle 9. dliCycle is rescheduled to 8 so the NMI fires at 9.

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.dliCycle = 7;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle8 = NMI_DLI;
  ctx.ioData.nmiTiming.enabledOnCycle7Mask = NMI_DLI;

  // Cycle 7: NMIST set, no NMI yet
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7 (NMIST only)");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0, "NMIST should be set at cycle 7");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "cycle-7 enable should delay NMI from cycle 8 to cycle 9");
  assert.equal(ctx.ioData.dliCycle, 8, "DLI rescheduled to cycle 8 so NMI fires at cycle 9");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);

  ctx.ioData.clock = 9;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 1, "delayed NMI should fire on cycle 9");
  assert.equal(ctx.ioData.dliCycle, CYCLE_NEVER);
}

function testCycle8EnableIsTooLateForCurrentDli() {
  // AHRM 4.8: NMIEN enabled on cycle 8 is too late to trigger the current DLI.
  // Two-step: cycle 7 sets NMIST (enabled=0 so no NMI path queued),
  //           cycle 8 fires the NMI phase but enabledByCycle7=0 means no NMI.

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.dliCycle = 7;
  ctx.ioData.nmiTiming.enabledByCycle7 = 0;
  ctx.ioData.nmiTiming.enabledByCycle8 = NMI_DLI;
  ctx.ioData.nmiTiming.enabledOnCycle7Mask = 0;

  // Cycle 7: NMIST set, dliCycle stays at 7
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0, "NMIST set at cycle 7");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "cycle-8 enable should not trigger current-line DLI");
  assert.equal(ctx.ioData.dliCycle, CYCLE_NEVER);
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);
}

function testCycle8DisableSuppressesCurrentDli() {
  // AHRM 4.8: NMIEN disabled on cycle 8 suppresses the NMI even though
  // NMIST was set at cycle 7 (enabledByCycle7=NMI_DLI but enabledByCycle8=0).

  ctx.ioData.displayListFetchCycle = CYCLE_NEVER;
  ctx.ioData.clock = 7;
  ctx.ioData.dliCycle = 7;
  ctx.ioData.nmiTiming.enabledByCycle7 = NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle8 = 0;
  ctx.ioData.nmiTiming.enabledOnCycle7Mask = 0;

  // Cycle 7: NMIST set, dliCycle stays at 7
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "no NMI at cycle 7");
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0, "NMIST set at cycle 7");

  ctx.ioData.clock = 8;
  api.ioCycleTimedEvent(ctx);
  assert.equal(cpuLog.nmiCalls, 0, "cycle-8 disable should suppress current-line DLI");
  assert.equal(ctx.ioData.dliCycle, CYCLE_NEVER);
  assert.notEqual(ctx.ram[IO_NMIRES_NMIST] & NMI_DLI, 0);
}

for (const test of [
  testJvbWithDliUsesWaitForVblSemantics,
  testNmistDliPersistsOutsideVblank,
  testNmistDliClearsAtVblankStart,
  testDliNmistAtCycle7NmiAtCycle8,
  testVbiTriggersAtLine248,
  testVbiCycle7EnableDelaysByOneCycle,
  testVbiCycle8DisableSuppressesCurrentLine,
  testCycle7EnableDelaysDliByOneCycle,
  testCycle8EnableIsTooLateForCurrentDli,
  testCycle8DisableSuppressesCurrentDli,
]) {
  resetMachine(machine);
  cpuLog.nmiCalls = 0;
  test();
}
console.log("antic_display_list_nmi tests passed");
