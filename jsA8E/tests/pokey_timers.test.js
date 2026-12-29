/* global console, require */

const assert = require("node:assert/strict");
const { loadMachine, resetMachine } = require("./core_machine.js");

const TIMER_1 = 0x01;
const TIMER_2 = 0x02;
const TIMER_4 = 0x04;
// All writes below happen on this cycle unless a test says otherwise.
const T = 1000;

const machine = loadMachine();
const { ctx, hw, io } = machine;

function write(cycle, address, value) {
  ctx.cycleCounter = cycle;
  ctx.accessAddress = address;
  io.ioAccess(ctx, value);
}

function read(cycle, address) {
  ctx.cycleCounter = cycle;
  ctx.accessAddress = address;
  return io.ioAccess(ctx, null);
}

// A machine whose 15/64 kHz clocks start at the given cycle.
function start(clockStart, audctl, audf) {
  resetMachine(machine);
  ctx.ioData.inDrawLine = false;
  write(clockStart, hw.IO_SKCTL_SKSTAT, 0x03);
  write(clockStart, hw.IO_AUDCTL_ALLPOT, audctl);
  setAudf(clockStart, audf);
}

function setAudf(cycle, audf) {
  audf.forEach((value, i) => write(cycle, hw.IO_AUDF1_POT0 + 2 * i, value));
}

// Timers that restart from STIMER on cycle T, with no underflow just before.
function startAtT(audctl, audf) {
  start(0, audctl, [0xff, 0xff, 0xff, 0xff]);
  write(T - 20, hw.IO_STIMER_KBCODE, 0);
  setAudf(T, audf);
  write(T, hw.IO_STIMER_KBCODE, 0);
}

// The cycles up to `to`, counted from T, at which IRQST shows a timer IRQ.
function timerIrqs(mask, to) {
  const irqs = [];
  write(ctx.cycleCounter, hw.IO_IRQEN_IRQST, 0x00); // clears IRQST
  write(ctx.cycleCounter, hw.IO_IRQEN_IRQST, mask);
  for (let cycle = ctx.cycleCounter + 1; cycle <= T + to; cycle++) {
    ctx.cycleCounter = cycle;
    if (cycle >= ctx.ioData.pokeyTimerCycle) machine.pokey.sync(ctx, cycle);
    if (ctx.ram[hw.IO_IRQEN_IRQST] & mask) continue;
    irqs.push(cycle - T);
    ctx.ram[hw.IO_IRQEN_IRQST] |= mask;
  }
  return irqs;
}

// AHRM 5.3: at 1.79 MHz a timer period is AUDF + 4 cycles, AUDF + 7 for a
// linked pair, and STIMER reloads the counters three cycles after the write.
function testMachineClockPeriods() {
  startAtT(0x40, [0]);
  assert.deepEqual(timerIrqs(TIMER_1, 20), [8, 12, 16, 20], "AUDF1=0");

  startAtT(0x40, [5]);
  assert.deepEqual(timerIrqs(TIMER_1, 40), [13, 22, 31, 40], "AUDF1=5");

  startAtT(0x50, [0, 0]);
  assert.deepEqual(timerIrqs(TIMER_2, 32), [11, 18, 25, 32], "linked timers 1+2 at $0000");

  // The 19200 baud setting of the SIO bus.
  startAtT(0x28, [0, 0, 0x28, 0]);
  assert.deepEqual(timerIrqs(TIMER_4, 150), [51, 98, 145], "linked timers 3+4 at $0028");
}

// The low timer of a linked pair fires at its own period: 256 clocks, and once
// more for the remainder (AHRM 5.3).
function testLinkedLowTimer() {
  startAtT(0x50, [0x40, 0x01]);
  const low = timerIrqs(TIMER_1, 1000);
  startAtT(0x50, [0x40, 0x01]);
  const high = timerIrqs(TIMER_2, 1000);
  assert.deepEqual(high, [0x140 + 11, 2 * 0x140 + 18, 3 * 0x140 + 25].filter((c) => c <= 1000));
  assert.equal(low.filter((c) => c < high[0]).length, 2, "low timer underflows per period");
  assert.equal(low[1] + 3, high[0], "the high timer follows its low timer by three cycles");
}

// The 64 and 15 kHz clocks start 19 and 78 cycles after initialization mode and
// nothing else moves them, STIMER included (AHRM 5.2, 5.3).
function testSlowClocksAreFreeRunning() {
  start(T, 0x00, [0]);
  assert.deepEqual(timerIrqs(TIMER_1, 90), [24, 52, 80], "64 kHz clock");

  start(T, 0x01, [0]);
  assert.deepEqual(timerIrqs(TIMER_1, 320), [83, 197, 311], "15 kHz clock");

  start(T, 0x00, [1]);
  write(T + 30, hw.IO_STIMER_KBCODE, 0);
  assert.deepEqual(timerIrqs(TIMER_1, 140), [80, 136], "STIMER between two clock pulses");

  start(T, 0x40, [10, 0]);
  write(T + 100, hw.IO_SKCTL_SKSTAT, 0x00);
  assert.equal(timerIrqs(TIMER_2, 1000).length, 0, "initialization mode stops the 64 kHz clock");
  assert.ok(timerIrqs(TIMER_1, 2000).length > 60, "but not the 1.79 MHz clock");
}

function testReloads() {
  // STIMER is too late for an underflow that shows by its reload cycle, but
  // takes out a later one (AHRM 5.3).
  startAtT(0x40, [0]);
  write(T + 4, hw.IO_STIMER_KBCODE, 0);
  assert.deepEqual(timerIrqs(TIMER_1, 16), [12, 16], "STIMER before the underflow");
  startAtT(0x40, [0]);
  write(T + 5, hw.IO_STIMER_KBCODE, 0);
  assert.deepEqual(timerIrqs(TIMER_1, 17), [8, 13, 17], "STIMER during the underflow");

  // AUDF is read when the counter reloads.
  startAtT(0x40, [20]);
  write(T + 10, hw.IO_AUDF1_POT0, 3);
  assert.deepEqual(timerIrqs(TIMER_1, 40), [28, 35], "AUDF written while counting");

  // Switching the clock keeps the count. The timer reloads with 11 pulses
  // after its first underflow; four of them pass before the switch.
  start(T, 0x00, [10]);
  write(T + 19 + 28 * 4 + 5, hw.IO_AUDCTL_ALLPOT, 0x40);
  assert.equal(timerIrqs(TIMER_1, 160)[0], 19 + 28 * 4 + 5 + 7 + 5, "AUDCTL clock switch");
}

// Two-tone mode: timers 1 and 2 reload together, two cycles after the reload of
// the one that ran out (AHRM 5.6).
function testTwoToneMode() {
  startAtT(0x40, [0, 0xff]);
  write(T, hw.IO_SKCTL_SKSTAT, 0x0b);
  assert.deepEqual(timerIrqs(TIMER_1, 20), [8, 14, 20], "timer 1 resync");

  // Force break sends a 0: timer 1 no longer resyncs timer 2.
  startAtT(0x40, [0, 1]);
  write(T, hw.IO_SKCTL_SKSTAT, 0x0b);
  assert.equal(timerIrqs(TIMER_2, 1000).length, 0, "timer 1 keeps resetting timer 2");
  startAtT(0x40, [0, 1]);
  write(T, hw.IO_SKCTL_SKSTAT, 0x8b);
  assert.ok(timerIrqs(TIMER_2, 1000).length > 15, "force break leaves timer 2 running");
}

// Asynchronous receive mode holds timers 3 and 4 until a byte comes in.
function testAsynchronousReceiveHoldsTimers() {
  start(0, 0x28, [0, 0, 0x28, 0]);
  write(T - 100, hw.IO_SKCTL_SKSTAT, 0x13);
  assert.equal(timerIrqs(TIMER_4, 1000).length, 0);
  write(T + 1000, hw.IO_SKCTL_SKSTAT, 0x03);
  assert.ok(timerIrqs(TIMER_4, 2000).length > 15);
}

// AHRM 5.5: STA SKCTL + LDA RANDOM (four cycles) reads $1F in 9-bit mode, and
// reads one scan line apart follow a known sequence.
function testRandom() {
  start(T, 0x80, []);
  assert.equal(read(T + 4, hw.IO_SKREST_RANDOM), 0x1f, "9-bit RANDOM after initialization mode");

  const lines = [];
  for (let i = 0; i < 511; i++) {
    lines.push(read(T + 114 * i, hw.IO_SKREST_RANDOM).toString(16).padStart(2, "0"));
  }
  assert.ok(lines.concat(lines).join(" ").includes("00 df ee 16 b9"), "9-bit RANDOM once per scan line");

  write(T + 100000, hw.IO_SKCTL_SKSTAT, 0x00);
  assert.equal(read(T + 100100, hw.IO_SKREST_RANDOM), 0xff, "initialization mode");
}

// Square waves of channel 1 as the audio output sees them.
function testAudioOutput() {
  const channel = () => ctx.ioData.pokey.channels[0].output;
  const toggles = function (cycles) {
    let count = 0;
    let last = channel();
    for (let i = 0; i < cycles; i++) {
      machine.pokey.sync(ctx, ++ctx.cycleCounter);
      if (channel() !== last) count++;
      last = channel();
    }
    return count;
  };

  start(0, 0x40, [0]);
  write(T, hw.IO_AUDC1_POT1, 0xa8);
  assert.equal(toggles(400), 100, "1.79 MHz AUDF1=0");
  write(ctx.cycleCounter, hw.IO_AUDCTL_ALLPOT, 0x00);
  toggles(100);
  assert.equal(toggles(280), 10, "64 kHz AUDF1=0");
  write(ctx.cycleCounter, hw.IO_STIMER_KBCODE, 0);
  assert.equal(channel(), 1, "STIMER sets the output");

  // Silence, then the four DAC levels of the volume bits and the speaker line.
  const mix = function (setup) {
    start(0, 0x00, []);
    const audio = machine.pokey.createState(48000);
    ctx.ioData.pokeyAudio = audio;
    write(0, hw.IO_CONSOL, 0x08);
    machine.pokey.sync(ctx, 400);
    ctx.cycleCounter = 400;
    setup();
    machine.pokey.sync(ctx, 480);
    const samples = machine.pokey.drain(audio, 0);
    return samples[samples.length - 1];
  };
  const volume = (value) => mix(() => write(400, hw.IO_AUDC2_POT3, 0x10 | value));
  assert.equal(volume(0), 0, "volume 0");
  assert.ok(volume(1) > 0 && volume(2) > volume(1) && volume(8) > volume(4), "DAC steps");
  assert.ok(mix(() => write(400, hw.IO_CONSOL, 0x00)) > volume(4), "CONSOL speaker line");
}

testMachineClockPeriods();
testLinkedLowTimer();
testSlowClocksAreFreeRunning();
testReloads();
testTwoToneMode();
testAsynchronousReceiveHoldsTimers();
testRandom();
testAudioOutput();

console.log("pokey_timers tests passed");
