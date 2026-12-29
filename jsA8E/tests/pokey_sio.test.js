/* global console, require */

const assert = require("node:assert/strict");
const { loadMachine, resetMachine } = require("./core_machine.js");

const PROGRAM_ADDRESS = 0x2000;
const IDLE_ADDRESS = 0x2100;
const FLAG_I = 0x04;

const IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE = 0x08;
const IRQ_SERIAL_OUTPUT_DATA_NEEDED = 0x10;
const IRQ_SERIAL_INPUT_DATA_READY = 0x20;

const machine = loadMachine();

// A machine without scan lines, so only the CPU and POKEY run.
function loadSystem() {
  resetMachine(machine);
  const ctx = machine.ctx;
  ctx.ioData.inDrawLine = false;
  ctx.ioData.displayListFetchCycle = machine.hw.CYCLE_NEVER;
  machine.state.initHardwareDefaults(ctx);
  machine.state.cycleTimedEventUpdate(ctx);
  return { CPU: machine.CPU, hw: machine.hw, ctx: ctx, pokey: machine.pokey };
}

function executeAbsolute(system, opcode, address) {
  const ctx = system.ctx;
  ctx.ram[PROGRAM_ADDRESS] = opcode;
  ctx.ram[PROGRAM_ADDRESS + 1] = address & 0xff;
  ctx.ram[PROGRAM_ADDRESS + 2] = (address >> 8) & 0xff;
  ctx.cpu.pc = PROGRAM_ADDRESS;
  ctx.cpu.ps |= FLAG_I;
  system.CPU.executeOne(ctx);
}

function cpuWrite(system, address, value) {
  system.ctx.cpu.a = value & 0xff;
  executeAbsolute(system, 0x8d, address); // STA abs
}

function cpuRead(system, address) {
  executeAbsolute(system, 0xad, address); // LDA abs
  return system.ctx.cpu.a;
}

// Run an idle loop with IRQs masked so the timed events fire.
function runCycles(system, cycles) {
  const ctx = system.ctx;
  const end = ctx.cycleCounter + cycles;
  ctx.ram[IDLE_ADDRESS] = 0x4c; // JMP IDLE_ADDRESS
  ctx.ram[IDLE_ADDRESS + 1] = IDLE_ADDRESS & 0xff;
  ctx.ram[IDLE_ADDRESS + 2] = IDLE_ADDRESS >> 8;
  ctx.cpu.pc = IDLE_ADDRESS;
  ctx.cpu.ps |= FLAG_I;
  system.CPU.run(ctx, end);
}

function sioChecksum(bytes) {
  let sum = 0;
  for (const b of bytes) {
    sum += b;
    sum = (sum & 0xff) + (sum >> 8);
  }
  return sum;
}

// A blank single density image (720 sectors of 128 bytes) in drive 1.
function mountBlankDisk(system) {
  const bytes = new Uint8Array(16 + 720 * 128);
  bytes[0] = 0x96;
  bytes[1] = 0x02;
  bytes[2] = (720 * 128 / 16) & 0xff;
  bytes[3] = (720 * 128 / 16) >> 8;
  bytes[4] = 128;
  system.ctx.ioData.diskImages = [{ bytes: bytes, size: bytes.length }];
  system.ctx.ioData.deviceSlots[0] = 0;
}

function waitSerialInput(system) {
  const hw = system.hw;
  for (let i = 0; i < 100; i++) {
    if ((cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_INPUT_DATA_READY) === 0)
      {return true;}
    runCycles(system, 100);
  }
  return false;
}

// Send a command frame at 19200 baud the way the OS does, then collect up to
// max response bytes, acknowledging each serial input IRQ.
function sioCommand(system, device, command, checksumError, max) {
  const hw = system.hw;
  const frame = [device, command, 0x01, 0x00];
  frame.push(sioChecksum(frame) ^ checksumError);

  cpuWrite(system, hw.IO_SKCTL_SKSTAT, 0x00); // reset the serial port
  cpuWrite(system, hw.IO_AUDF3_POT4, 0x28);
  cpuWrite(system, hw.IO_AUDF4_POT6, 0x00);
  cpuWrite(system, hw.IO_AUDCTL_ALLPOT, 0x28);
  cpuWrite(system, hw.IO_SKCTL_SKSTAT, 0x23);
  cpuWrite(system, hw.IO_IRQEN_IRQST, 0x00);
  cpuWrite(system, hw.IO_PBCTL, 0x34); // assert the command line
  for (const b of frame) {
    cpuWrite(system, hw.IO_SEROUT_SERIN, b);
    runCycles(system, 1000);
  }
  cpuWrite(system, hw.IO_PBCTL, 0x3c);
  cpuWrite(system, hw.IO_SKCTL_SKSTAT, 0x13);
  cpuWrite(system, hw.IO_IRQEN_IRQST, IRQ_SERIAL_INPUT_DATA_READY);

  const response = [];
  while (response.length < (max || 140) && waitSerialInput(system)) {
    response.push(cpuRead(system, hw.IO_SEROUT_SERIN));
    cpuWrite(system, hw.IO_IRQEN_IRQST, 0x00);
    cpuWrite(system, hw.IO_IRQEN_IRQST, IRQ_SERIAL_INPUT_DATA_READY);
  }
  return response;
}

function testSioDriveAnswersOnlyValidD1Frames() {
  const system = loadSystem();
  mountBlankDisk(system);

  // AHRM 10.2, Table 44: ACK, Complete, drive status, inverted FDC status
  // ($FF), format timeout, unused byte, checksum.
  const status = sioCommand(system, 0x31, 0x53, 0);
  assert.deepEqual(status, [0x41, 0x43, 0x10, 0xff, 0xe0, 0x00, sioChecksum([0x10, 0xff, 0xe0, 0x00])]);

  // AHRM 9.1: no NAK for other device IDs or a bad checksum; the OS times out.
  assert.deepEqual(sioCommand(system, 0x32, 0x53, 0), [], "unmounted D2:");
  assert.deepEqual(sioCommand(system, 0x40, 0x53, 0), [], "printer ID");
  assert.deepEqual(sioCommand(system, 0x31, 0x53, 0x01), [], "bad command frame checksum");

  // An unsupported command to the drive is NAKed.
  assert.deepEqual(sioCommand(system, 0x31, 0x58, 0), [0x4e], "unsupported command");

  // AHRM 10.2: format returns a sector-sized bad sector list ended by $FFFF.
  const format = sioCommand(system, 0x31, 0x21, 0);
  const list = new Array(128).fill(0xff);
  assert.deepEqual(format, [0x41, 0x43].concat(list, [sioChecksum(list)]), "format");
}

// Bytes sent while the command line is high belong to no command, and a frame
// must have exactly five bytes (AHRM 9.1).
function testCommandLineFramesCommands() {
  const system = loadSystem();
  const hw = system.hw;
  mountBlankDisk(system);
  const send = function (bytes, asserted) {
    cpuWrite(system, hw.IO_PBCTL, asserted ? 0x34 : 0x3c);
    for (const b of bytes) {
      cpuWrite(system, hw.IO_SEROUT_SERIN, b);
      runCycles(system, 1000);
    }
    cpuWrite(system, hw.IO_PBCTL, 0x3c);
    runCycles(system, 5000);
    return system.ctx.ioData.sioInSize > 0 || system.ctx.ioData.sioInIndex > 0;
  };
  const status = [0x31, 0x53, 0x01, 0x00, 0x85];
  assert.equal(send(status, false), false, "command line high");
  assert.equal(send([0x31].concat(status), true), false, "six bytes");
  assert.equal(send(status.slice(0, 4), true), false, "four bytes");
  assert.equal(send(status, true), true, "a valid frame");
}

// A sector write: command frame, ACK, data frame, ACK and Complete.
function testSectorWrite() {
  const system = loadSystem();
  mountBlankDisk(system);
  const data = Array.from({ length: 128 }, (unused, i) => (i * 7) & 0xff);
  assert.deepEqual(sioCommand(system, 0x31, 0x50, 0), [0x41], "ACK of the command");
  for (const b of data.concat(sioChecksum(data))) {
    cpuWrite(system, system.hw.IO_SEROUT_SERIN, b);
    runCycles(system, 1000);
  }
  const answer = [];
  while (answer.length < 4 && waitSerialInput(system)) {
    answer.push(cpuRead(system, system.hw.IO_SEROUT_SERIN));
    cpuWrite(system, system.hw.IO_IRQEN_IRQST, 0x00);
    cpuWrite(system, system.hw.IO_IRQEN_IRQST, IRQ_SERIAL_INPUT_DATA_READY);
  }
  assert.deepEqual(answer, [0x41, 0x43], "ACK and Complete of the data");
  assert.deepEqual(Array.from(system.ctx.ioData.diskImages[0].bytes.subarray(16, 144)), data);
}

function testSerinReadsHaveNoSideEffects() {
  const system = loadSystem();
  const hw = system.hw;
  mountBlankDisk(system);

  // AHRM 5.6: SERIN keeps the last byte; reading it changes nothing.
  assert.deepEqual(sioCommand(system, 0x31, 0x53, 0, 1), [0x41]);
  assert.equal(cpuRead(system, hw.IO_SEROUT_SERIN), 0x41);
  assert.equal(cpuRead(system, hw.IO_SEROUT_SERIN), 0x41, "second SERIN read");

  // The drive keeps sending at its own pace. Bytes that arrive while the
  // serial input IRQ is still pending overrun SERIN: SKSTAT bit 5 drops.
  assert.ok(cpuRead(system, hw.IO_SKCTL_SKSTAT) & 0x20, "overrun reported too early");
  runCycles(system, 20000);
  assert.equal(
    cpuRead(system, hw.IO_SEROUT_SERIN),
    sioChecksum([0x10, 0xff, 0xe0, 0x00]),
    "SERIN holds the last status byte",
  );
  assert.equal(cpuRead(system, hw.IO_SKCTL_SKSTAT) & 0x20, 0, "overrun bit");

  // SKRES resets SKSTAT bits 5-7 (AHRM 14.4).
  cpuWrite(system, hw.IO_SKREST_RANDOM, 0x00);
  assert.equal(cpuRead(system, hw.IO_SKCTL_SKSTAT) & 0xe0, 0xe0, "SKRES");

  // Reading SERIN with nothing to receive schedules no phantom bytes.
  cpuRead(system, hw.IO_SEROUT_SERIN);
  assert.equal(system.ctx.ioData.serialInputDataReadyCycle, hw.CYCLE_NEVER);
}

function testSerialOutputCompletesForAnyByte() {
  const system = loadSystem();
  const hw = system.hw;

  // 19200 baud: linked timers 3+4 at $0028 give 47-cycle half bits, so a
  // 10-bit byte takes 940 cycles (AHRM 5.6).
  cpuWrite(system, hw.IO_SKCTL_SKSTAT, 0x00);
  cpuWrite(system, hw.IO_AUDF3_POT4, 0x28);
  cpuWrite(system, hw.IO_AUDF4_POT6, 0x00);
  cpuWrite(system, hw.IO_AUDCTL_ALLPOT, 0x28);
  cpuWrite(system, hw.IO_SKCTL_SKSTAT, 0x23);
  cpuWrite(system, hw.IO_IRQEN_IRQST, IRQ_SERIAL_OUTPUT_DATA_NEEDED);

  // A lone byte that is no SIO frame still completes.
  cpuWrite(system, hw.IO_SEROUT_SERIN, 0x00);
  assert.ok(cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE, "busy after SEROUT");
  runCycles(system, 200);
  assert.equal(cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_OUTPUT_DATA_NEEDED, 0, "output needed");
  assert.ok(cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE, "idle too early");

  // A second byte loads when the first ends, so the output stays busy.
  cpuWrite(system, hw.IO_IRQEN_IRQST, 0x00);
  cpuWrite(system, hw.IO_SEROUT_SERIN, 0x55);
  runCycles(system, 1000);
  assert.ok(cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE, "idle between bytes");
  runCycles(system, 1000);
  assert.equal(cpuRead(system, hw.IO_IRQEN_IRQST) & IRQ_SERIAL_OUTPUT_TRANSMISSION_DONE, 0, "busy after two bytes");
}

testSioDriveAnswersOnlyValidD1Frames();
testCommandLineFramesCommands();
testSectorWrite();
testSerinReadsHaveNoSideEffects();
testSerialOutputCompletesForAnyByte();
console.log("pokey_sio tests passed");
