/* global console, require */

const assert = require("node:assert/strict");
const { loadMachine, resetMachine } = require("./core_machine.js");

const SDLK_UP = 273;
const SDLK_DOWN = 274;
const SDLK_RIGHT = 275;
const SDLK_LEFT = 276;
const SDLK_A = 97;
const SDLK_B = 98;
const SDLK_LSHIFT = 304;
const SDLK_BREAK = 289;
const SDLK_F5 = 286;

const core = loadMachine();

// The keyboard/joystick glue on a machine with the keyboard scan and the
// keyboard IRQ enabled.
function loadInput() {
  resetMachine(core);
  const { context, ctx, hw } = core;
  const keys = context.A8EKeys.createApi();
  core.state.initHardwareDefaults(ctx);
  ctx.ram[hw.IO_PORTA] = 0xff;
  ctx.sram[hw.IO_IRQEN_IRQST] = hw.IRQ_OTHER_KEY_PRESSED | hw.IRQ_BREAK_KEY_PRESSED;
  core.pokey.skctlWrite(ctx, 0x03);

  const system = { hw: hw, ctx: ctx, ram: ctx.ram, warmResets: 0 };
  system.input = context.A8EInput.createApi(
    Object.assign({}, hw, {
      CPU: core.CPU,
      KEY_CODE_TABLE: keys.KEY_CODE_TABLE,
      browserKeyToSdlSym: keys.browserKeyToSdlSym,
    }),
  ).createRuntime({
    machine: core,
    isReady: function () {
      return true;
    },
    warmReset: function () {
      system.warmResets++;
    },
    pokey: core.pokey,
  });
  return system;
}

// Reads and acknowledges an IRQ latched in IRQST.
function takeIrq(system, mask) {
  const irqst = system.hw.IO_IRQEN_IRQST;
  const pending = (system.ram[irqst] & mask) === 0;
  system.ram[irqst] |= mask;
  return pending;
}

function keyDown(system, sym, shiftKey) {
  return system.input.onKeyDown({ sdlSym: sym, shiftKey: !!shiftKey });
}

function keyUp(system, sym, shiftKey) {
  return system.input.onKeyUp({ sdlSym: sym, shiftKey: !!shiftKey });
}

function keyHeld(system) {
  return (system.ram[system.hw.IO_SKCTL_SKSTAT] & 0x04) === 0;
}

function testShiftArrowSendsCursorKeysAndReleases() {
  const system = loadInput();
  const hw = system.hw;
  // AHRM 5.8 Table 11: Ctrl + - = + * are the Atari cursor keys.
  const cases = [
    [SDLK_UP, 0x8e],
    [SDLK_DOWN, 0x8f],
    [SDLK_LEFT, 0x86],
    [SDLK_RIGHT, 0x87],
  ];
  for (const [sym, code] of cases) {
    keyDown(system, sym, true);
    assert.equal(system.ram[hw.IO_STIMER_KBCODE], code, "Shift+arrow " + sym + " key code");
    assert.ok(takeIrq(system, hw.IRQ_OTHER_KEY_PRESSED), "a key press should raise the keyboard IRQ");
    assert.equal(keyHeld(system), true, "Shift+arrow " + sym + " should hold SKSTAT bit 2 low");
    assert.equal(system.ram[hw.IO_PORTA], 0xff, "Shift+arrow " + sym + " must not move the joystick");

    // Shift may already be up when the arrow is released.
    keyUp(system, sym, false);
    assert.equal(keyHeld(system), false, "releasing Shift+arrow " + sym + " should set SKSTAT bit 2");
  }

  // A plain arrow is the joystick and must not touch the keyboard.
  keyDown(system, SDLK_UP, false);
  assert.equal(system.ram[hw.IO_PORTA], 0xfe, "Up should move joystick 1 up");
  assert.equal(keyHeld(system), false, "Up must not report a held key");
  keyUp(system, SDLK_UP, false);
  assert.equal(system.ram[hw.IO_PORTA], 0xff, "releasing Up should center the joystick");

  // A cursor key released while another key is held keeps bit 2 low.
  keyDown(system, SDLK_A, false);
  keyDown(system, SDLK_DOWN, true);
  keyUp(system, SDLK_DOWN, true);
  assert.equal(keyHeld(system), true, "A is still held after Shift+Down is released");
  keyUp(system, SDLK_A, false);
  assert.equal(keyHeld(system), false, "releasing the last key should set SKSTAT bit 2");
}

// AHRM 5.8, with the debounce enabled as the OS sets it: a second key only
// registers once the first one is up.
function testSecondKeyWaitsForTheFirst() {
  const system = loadInput();
  const hw = system.hw;
  const key = hw.IRQ_OTHER_KEY_PRESSED;
  keyDown(system, SDLK_A, false);
  assert.equal(system.ram[hw.IO_STIMER_KBCODE], 0x3f, "A");
  assert.ok(takeIrq(system, key));
  keyDown(system, SDLK_B, false);
  assert.ok(!takeIrq(system, key), "B while A is held");
  assert.equal(system.ram[hw.IO_STIMER_KBCODE], 0x3f, "KBCODE still shows A");
  keyUp(system, SDLK_A, false);
  assert.ok(takeIrq(system, key), "B registers when A is released");
  assert.equal(system.ram[hw.IO_STIMER_KBCODE], 0x15, "B");

  // SKSTAT bit 6 reports a key that came before the last IRQ was handled.
  keyUp(system, SDLK_B, false);
  keyDown(system, SDLK_A, false);
  assert.ok(system.ram[hw.IO_SKCTL_SKSTAT] & 0x40, "no overrun yet");
  keyUp(system, SDLK_A, false);
  keyDown(system, SDLK_B, false);
  assert.equal(system.ram[hw.IO_SKCTL_SKSTAT] & 0x40, 0, "keyboard overrun");
}

// SKCTL bit 1 enables the keyboard scan (AHRM 5.8).
function testDisabledScanSeesNoKeys() {
  const system = loadInput();
  const hw = system.hw;
  const irqs = hw.IRQ_OTHER_KEY_PRESSED | hw.IRQ_BREAK_KEY_PRESSED;
  core.pokey.skctlWrite(system.ctx, 0x01);
  keyDown(system, SDLK_A, false);
  keyDown(system, SDLK_BREAK, false);
  keyDown(system, SDLK_LSHIFT, true);
  assert.equal(system.ram[hw.IO_IRQEN_IRQST] & irqs, irqs, "no IRQs");
  assert.equal(system.ram[hw.IO_SKCTL_SKSTAT] & 0x0c, 0x0c, "no key and no Shift");
  core.pokey.skctlWrite(system.ctx, 0x03);
  assert.equal(system.ram[hw.IO_SKCTL_SKSTAT] & 0x0c, 0x00, "the scan finds both");
  assert.ok(takeIrq(system, hw.IRQ_OTHER_KEY_PRESSED), "and reports the key");
}

function testResetKeyUsesWarmReset() {
  const system = loadInput();
  keyDown(system, SDLK_UP, false);
  keyDown(system, SDLK_F5, false);
  assert.equal(system.warmResets, 1, "F5 should run the XL warm reset");
  assert.equal(system.ram[system.hw.IO_PORTA], 0xff, "F5 should center the joystick");
}

function testReleaseAllKeepsCartridgeSense() {
  const system = loadInput();
  system.input.releaseAll();
  // TRIG3 is the cartridge sense line (AHRM 2.8), not a joystick trigger.
  assert.equal(system.ram[system.hw.IO_COLPM1_TRIG3], 0x00, "releaseAll must not set TRIG3");
  assert.equal(system.ram[system.hw.IO_GRAFP3_TRIG0], 0x01, "releaseAll should release TRIG0");
}

testShiftArrowSendsCursorKeysAndReleases();
testSecondKeyWaitsForTheFirst();
testDisabledScanSeesNoKeys();
testResetKeyUsesWarmReset();
testReleaseAllKeepsCartridgeSense();

console.log("keyboard_input tests passed");
