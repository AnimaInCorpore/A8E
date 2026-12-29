/* global console, require */

// Runs small programs on the beam clock and checks the cycle on which the CPU
// touches a register, polls its interrupts and comes back from WSYNC. Mirrors
// the CPU tests in antic_timing_probe.c and antic_dma_probe.c.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, step } = require("./core_machine");

const PROGRAM = 0x2000;
const NMI_HANDLER = 0x3000;
const IRQ_HANDLER = 0x4000;
const FLAG_I = 0x04;
const NOP = 0xea;
const STA_ABS = 0x8d;
const INC_ABS = 0xee;

// Puts a program at $2000 (NOPs behind it) and the beam on startCycle of a
// line that begins on cycle 0.
function prepare(machine, bytes, startCycle) {
  const { ctx, state } = machine;
  resetMachine(machine);
  ctx.ram[0xfffa] = NMI_HANDLER & 0xff;
  ctx.ram[0xfffb] = NMI_HANDLER >> 8;
  ctx.ram[0xfffc] = PROGRAM & 0xff;
  ctx.ram[0xfffd] = PROGRAM >> 8;
  ctx.ram[0xfffe] = IRQ_HANDLER & 0xff;
  ctx.ram[0xffff] = IRQ_HANDLER >> 8;
  ctx.ram.fill(NOP, PROGRAM, PROGRAM + 0x100);
  ctx.ram.fill(NOP, NMI_HANDLER, NMI_HANDLER + 0x10);
  ctx.ram.fill(NOP, IRQ_HANDLER, IRQ_HANDLER + 0x10);
  ctx.ram.set(bytes, PROGRAM);

  machine.CPU.reset(ctx);
  ctx.irqPending = ctx.irqDetected = 0;
  ctx.cpu.ps = 0;
  ctx.cpu.sp = 0xff;
  ctx.cycleCounter = startCycle;
  ctx.ioData.clock = startCycle;
  state.cycleTimedEventUpdate(ctx);
}

function armDli(machine, cycle) {
  const { ctx, hw } = machine;
  ctx.sram[hw.IO_NMIEN] = hw.NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle7 = hw.NMI_DLI;
  ctx.ioData.nmiTiming.enabledByCycle8 = hw.NMI_DLI;
  ctx.ioData.dliCycle = cycle || 7;
  machine.state.cycleTimedEventUpdate(ctx);
}

// Steps the beam until PC reaches the address and returns the cycle after
// that, or 0 if PC never gets there.
function runUntilPc(machine, address, limit) {
  const ctx = machine.ctx;
  while (ctx.cpu.pc !== address && ctx.ioData.clock < (limit || 100)) step(machine, 1);
  return ctx.cpu.pc === address ? ctx.cycleCounter : 0;
}

// AHRM 4.8: the NMI drops on cycle 8, the entry sequence starts on cycle 10 at
// the earliest and the handler on cycle 17.
function testNmiEntryCycle(machine) {
  const { ctx, hw } = machine;
  const storeNmien = [STA_ABS, hw.IO_NMIEN & 0xff, hw.IO_NMIEN >> 8];

  prepare(machine, [NOP], 0);
  armDli(machine);
  assert.equal(runUntilPc(machine, NMI_HANDLER), 17, "NOP on cycles 8-9");

  prepare(machine, [NOP], 1);
  armDli(machine);
  assert.equal(runUntilPc(machine, NMI_HANDLER), 18, "a NOP ending on cycle 8 has already polled");

  prepare(machine, storeNmien, 4);
  ctx.cpu.a = hw.NMI_DLI;
  ctx.ioData.dliCycle = 7;
  machine.state.cycleTimedEventUpdate(ctx);
  assert.equal(runUntilPc(machine, NMI_HANDLER), 19, "enabling on cycle 7 delays the NMI");

  prepare(machine, storeNmien, 5);
  ctx.cpu.a = 0;
  armDli(machine);
  assert.equal(runUntilPc(machine, NMI_HANDLER), 0, "disabling on cycle 8 suppresses the NMI");
}

// AHRM 3.4, 4.8: a BRK that starts on cycle 4 loses the NMI of cycle 8; one
// that starts on 5-9 jumps to the NMI handler.
function testNmiDuringInterruptEntry(machine) {
  const { ctx } = machine;
  for (let start = 3; start <= 9; start++) {
    const label = "BRK on cycle " + start;
    const handler = start >= 5 ? NMI_HANDLER : IRQ_HANDLER;
    prepare(machine, [0x00], start);
    armDli(machine);
    assert.equal(runUntilPc(machine, handler), start + 7, label);
    assert.equal(ctx.ram[0x01fe], 0x02, label + " should push PC+2");
    assert.equal(ctx.ram[0x01fd] & 0x10, 0x10, label + " should push B=1");

    // The first handler instruction always runs. Only the NMI that came after
    // the vector was chosen (start on 3) is still outstanding.
    assert.equal(runUntilPc(machine, handler + 1), start + 9, label + ": first handler NOP");
    if (start === 3) {
      assert.equal(runUntilPc(machine, NMI_HANDLER), start + 16, label + ": late NMI");
    } else {
      assert.equal(runUntilPc(machine, handler + 2), start + 11, label + ": NMI taken twice");
    }
  }
}

// AHRM 3.4: CLI, SEI and PLP change I after the interrupt poll, so they act
// one instruction late; RTI acts at once. A taken branch that stays on its
// page does not poll in its extra cycle.
function testIrqPolling(machine) {
  const { ctx } = machine;

  prepare(machine, [0x58], 60); // CLI
  ctx.cpu.ps |= FLAG_I;
  ctx.irqPending = 1;
  assert.equal(runUntilPc(machine, IRQ_HANDLER), 71, "CLI lets one more NOP run");

  prepare(machine, [0x78], 60); // SEI
  ctx.irqPending = 1;
  assert.equal(runUntilPc(machine, IRQ_HANDLER), 69, "an IRQ during SEI is still taken");
  assert.equal(ctx.ram[0x01fd] & FLAG_I, FLAG_I, "SEI: the IRQ should push I=1");

  prepare(machine, [0x40], 60); // RTI to $2080 with I=0
  ctx.cpu.sp = 0xfc;
  ctx.ram.set([0x00, 0x80, 0x20], 0x01fd);
  ctx.cpu.ps |= FLAG_I;
  ctx.irqPending = 1;
  assert.equal(runUntilPc(machine, IRQ_HANDLER), 73, "RTI enables the IRQ at once");
  assert.equal(ctx.ram[0x01fe], 0x80, "RTI: no instruction may run before the IRQ");

  prepare(machine, [NOP], 60);
  step(machine, 1);
  ctx.irqPending = ctx.irqDetected = 1;
  assert.equal(runUntilPc(machine, IRQ_HANDLER), 69, "IRQ in the first cycle of a NOP");

  prepare(machine, [0xd0, 0x00], 60); // BNE +0
  step(machine, 1);
  ctx.irqPending = 1;
  assert.equal(runUntilPc(machine, IRQ_HANDLER), 72, "a taken branch lets one more NOP run");
}

function testRegisterAccessLandsOnTheLastCycle(machine) {
  const { ctx, hw } = machine;
  for (const [start, expected] of [[107, 10], [108, 11]]) {
    prepare(machine, [0xad, hw.IO_VCOUNT & 0xff, hw.IO_VCOUNT >> 8], start);
    ctx.ioData.video.currentDisplayLine = 21;
    ctx.ram[hw.IO_VCOUNT] = 10;
    runUntilPc(machine, PROGRAM + 3, 120);
    assert.equal(ctx.cpu.a, expected, "LDA VCOUNT reading on cycle " + (start + 3));
  }

  prepare(machine, [STA_ABS, hw.IO_CHBASE & 0xff, hw.IO_CHBASE >> 8], 60);
  runUntilPc(machine, PROGRAM + 3);
  assert.equal(ctx.ioData.chbaseTiming.pendingClock, 65, "STA CHBASE writing on cycle 63");
}

function prepareWsync(machine, opcode, writeCycle) {
  const { hw } = machine;
  const start = writeCycle - (opcode === INC_ABS ? 5 : 3);
  prepare(machine, [opcode, hw.IO_WSYNC & 0xff, hw.IO_WSYNC >> 8], start);
}

// AHRM 4.9: the NOP after the write finishes two cycles after the cycle on
// which it appears to start.
function testWsyncRestartCycle(machine) {
  const line = machine.hw.CYCLES_PER_LINE;
  const cases = [
    // opcode, write cycle, cycle stolen by DMA, NOP start
    [STA_ABS, 50, 0, 104],
    [STA_ABS, 102, 0, 104],
    [STA_ABS, 103, 0, 104],
    [STA_ABS, 104, 0, line + 104], // too late for this line
    [STA_ABS, 90, 91, 105], // no cycle for the opcode fetch
    [STA_ABS, 90, 105, 105],
    [INC_ABS, 90, 91, 105],
    [INC_ABS, 103, 0, 105], // writes on 102 and 103
    [INC_ABS, 104, 0, line + 104], // writes on 103 and 104
    [INC_ABS, 105, 0, line + 105],
  ];
  for (const [opcode, writeCycle, stolenCycle, nopStart] of cases) {
    prepareWsync(machine, opcode, writeCycle);
    if (stolenCycle) {
      // A waiting refresh cycle takes the bus on that cycle.
      while (machine.ctx.ioData.clock < stolenCycle) step(machine, 1);
      machine.ctx.ioData.drawLine.refreshDmaPending = 1;
    }
    assert.equal(
      runUntilPc(machine, PROGRAM + 4, 400),
      nopStart + 2,
      "$" + opcode.toString(16) + " WSYNC on " + writeCycle + ", DMA on " + stolenCycle,
    );
  }
}

// AHRM 4.9: the instruction after the WSYNC write has already been fetched
// when the CPU halts, so it completes before a DLI that arrives during the
// wait, and the DLI follows it at once.
function testWsyncNextInstructionRunsBeforeDli(machine) {
  const line = machine.hw.CYCLES_PER_LINE;
  prepareWsync(machine, STA_ABS, 104);
  armDli(machine, line + 7);
  assert.equal(runUntilPc(machine, PROGRAM + 4, 400), line + 106, "NOP after WSYNC");
  assert.equal(runUntilPc(machine, NMI_HANDLER, 400), line + 113, "DLI after WSYNC");
}

// The debugger can stop the CPU inside a line, and a snapshot can be taken
// while an instruction is waiting for its last cycle.
function testExecutionStateSurvivesASnapshot(machine) {
  const { ctx, CPU, hw } = machine;
  prepare(machine, [0xbd, 0xff, 0x20], 60); // LDA $20FF,X
  ctx.cpu.x = 1;
  ctx.ram[0x2100] = 0x5a;
  step(machine, 1);
  step(machine, 1);
  const saved = JSON.parse(JSON.stringify(CPU.exportExecutionState(ctx)));
  const counter = ctx.cycleCounter;
  CPU.reset(ctx);
  ctx.cpu.pc = PROGRAM;
  ctx.cycleCounter = counter;
  CPU.importExecutionState(ctx, saved);
  assert.equal(runUntilPc(machine, PROGRAM + 3), 65, "the restored LDA should end on cycle 64");
  assert.equal(ctx.cpu.a, 0x5a, "the restored LDA should read its operand");

  prepare(machine, [NOP], 60);
  CPU.importExecutionState(ctx, { haltEndCycle: 80 }); // older snapshot
  assert.equal(runUntilPc(machine, PROGRAM + 1), 82, "an old snapshot should keep its WSYNC halt");
  assert.equal(ctx.sram[hw.IO_WSYNC], 0);
}

const machine = loadMachine();
testNmiEntryCycle(machine);
testNmiDuringInterruptEntry(machine);
testIrqPolling(machine);
testRegisterAccessLandsOnTheLastCycle(machine);
testWsyncRestartCycle(machine);
testWsyncNextInstructionRunsBeforeDli(machine);
testExecutionStateSurvivesASnapshot(machine);
console.log("cpu_bus_timing.test.js passed");
