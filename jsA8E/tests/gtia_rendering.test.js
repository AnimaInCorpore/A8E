/* global console, require */

// GTIA (AHRM 6.2, 6.5-6.10): players and missiles, collisions, priorities, the
// GTIA modes and the color clock from which a register write counts. Mirrors
// antic_graphics_modes_probe.c.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, step } = require("./core_machine");

const machine = loadMachine();
const { ctx, hw } = machine;
const sram = ctx.sram;

const LINE = 8;
const PROGRAM = 0x5000;
const NOP = 0xea;
const STA_ABS = 0x8d;

// Prepares a later scan line of a mode line with one byte across the line.
function prepare(instruction, data, line) {
  resetMachine(machine);
  const io = ctx.ioData;
  io.video.currentDisplayLine = line === undefined ? LINE : line;
  io.nextDisplayListLine = io.video.currentDisplayLine + 1;
  io.currentDisplayListCommand = instruction;
  io.drawLine.playfieldLineBuffer.fill(data);
  ctx.ram.fill(NOP, PROGRAM, PROGRAM + 0x100);
  ctx.cpu.pc = PROGRAM;
  sram[hw.IO_DMACTL] = 0x22;
  sram[hw.IO_COLPF0] = 0x22;
  sram[hw.IO_COLPF1] = 0x0a;
  sram[hw.IO_COLPF2] = 0x94;
  sram[hw.IO_COLPF3] = 0x44;
}

function drawLine() {
  step(machine, hw.CYCLES_PER_LINE);
}

// Draws the line while the CPU writes a register on the given cycle.
function drawWithWrite(address, value, cycle) {
  ctx.ram.set([STA_ABS, address & 0xff, address >> 8], PROGRAM);
  ctx.cpu.a = value;
  ctx.haltEndCycle = cycle - 3; // STA writes on its fourth cycle
  drawLine();
}

function colorAt(colorClock) {
  return ctx.ioData.videoOut.pixels[LINE * hw.PIXELS_PER_LINE + 2 * colorClock];
}

// Runs one cycle of a line and tells whether ANTIC took the bus.
function stepDma(line, cycle) {
  const io = ctx.ioData;
  ctx.cycleCounter = 1000; // keeps the CPU off the bus
  io.video.currentDisplayLine = line;
  io.nextDisplayListLine = line + 1;
  io.clock = cycle;
  step(machine, 1);
  return ctx.cycleCounter - 1000;
}

function testPmgDmaLinesAndVdelay() {
  resetMachine(machine);
  sram[hw.IO_DMACTL] = 0x0c;
  sram[hw.IO_GRACTL] = 0x03;
  sram[hw.IO_PMBASE] = 0x20;
  ctx.ioData.drawLine.pmgDmactl = 0x0c;

  // AHRM 4.13: P/M DMA only runs on scan lines 8-247.
  for (const line of [0, 7, 248]) {
    assert.equal(stepDma(line, 0), 0, "missile DMA on line " + line);
    assert.equal(stepDma(line, 2), 0, "player DMA on line " + line);
  }

  // AHRM 6.5, 14.3: VDELAY only masks GTIA's load on even lines, per object;
  // ANTIC still takes the cycle. Missile 1 keeps its bits.
  sram[hw.IO_VDELAY] = 0x12;
  sram[hw.IO_GRAFM_TRIG1] = 0x0c;
  sram[hw.IO_GRAFP0_P1PL] = 0x5a;
  ctx.ram[0x2185] = 0xf3;
  ctx.ram[0x2205] = 0x81;
  assert.equal(stepDma(10, 0), 1, "masked missile fetch");
  assert.equal(sram[hw.IO_GRAFM_TRIG1], 0xff);
  assert.equal(stepDma(10, 2), 1, "masked player fetch");
  assert.equal(sram[hw.IO_GRAFP0_P1PL], 0x5a, "VDELAY holds GRAFP0 on an even line");
  stepDma(11, 2);
  assert.equal(sram[hw.IO_GRAFP0_P1PL], 0x81, "an odd line loads GRAFP0");

  // AHRM 4.13: player DMA turns missile DMA on, too.
  ctx.ioData.drawLine.pmgDmactl = 0x08;
  assert.equal(stepDma(11, 0), 1, "missile fetch with player DMA only");
}

// AHRM 6.5: without player DMA, GTIA loads what the CPU has on the bus.
function testPlayerLoadWithoutPlayerDma() {
  resetMachine(machine);
  sram[hw.IO_DMACTL] = 0x04;
  sram[hw.IO_GRACTL] = 0x02;
  ctx.ioData.drawLine.pmgDmactl = 0x04;
  ctx.cpu.pc = 0x4321;
  ctx.ram[0x4321] = 0x5a;
  assert.equal(stepDma(11, 2), 0, "no bus cycle for player 0");
  assert.equal(sram[hw.IO_GRAFP0_P1PL], 0x5a);
}

function testVisibleArea() {
  // AHRM 6.2: GTIA shows color clocks $22-$DD.
  prepare(0x00, 0);
  sram[hw.IO_COLBK] = 0x34;
  drawLine();
  assert.deepEqual([0x21, 0x22, 0xdd, 0xde].map(colorAt), [0x00, 0x34, 0x34, 0x00]);
}

function testCollisionsOnlyInsideVisibleArea() {
  // AHRM 6.6: collisions register at color clocks $22-$DD on lines 8-247.
  const cases = [
    [0x21, 8, 0],
    [0x22, 8, 2],
    [0xdd, 8, 2],
    [0xde, 8, 0],
    [0x80, 7, 0],
    [0x80, 247, 2],
    [0x80, 248, 0],
  ];
  for (const [hpos, line, expected] of cases) {
    prepare(0x00, 0, line);
    sram[hw.IO_GRAFP0_P1PL] = sram[hw.IO_GRAFP1_P2PL] = 0x80;
    sram[hw.IO_HPOSP0_M0PF] = sram[hw.IO_HPOSP1_M1PF] = hpos;
    drawLine();
    assert.equal(
      ctx.ram[hw.IO_SIZEM_P0PL] & 0x0f,
      expected,
      "P0PL at $" + hpos.toString(16) + " on line " + line,
    );
  }
}

// Draws objects at HPOS $30 over the first playfield pixel.
function drawObjects(options) {
  prepare(options.mode || 0x0e, options.data);
  if (options.mode === 0x02) {
    ctx.ioData.drawLine.playfieldLineBuffer.fill(0);
    sram[hw.IO_CHBASE] = 0x20;
    ctx.ram[0x2000] = options.data;
  }
  sram[hw.IO_COLPM0_TRIG2] = 0x21;
  sram[hw.IO_COLPM1_TRIG3] = 0x42;
  sram[hw.IO_COLPM2_PAL] = 0x46;
  sram[hw.IO_COLPM3] = 0x88;
  sram[hw.IO_PRIOR] = options.prior;
  sram[hw.IO_GRAFP0_P1PL] = options.grafP0 || 0;
  sram[hw.IO_GRAFP2_P3PL] = options.grafP2 || 0;
  sram[hw.IO_GRAFM_TRIG1] = options.grafM || 0;
  for (const register of [hw.IO_HPOSP0_M0PF, hw.IO_HPOSP2_M2PF, hw.IO_HPOSM0_P0PF, hw.IO_HPOSM1_P1PF]) {
    sram[register] = 0x30;
  }
  drawLine();
  return colorAt(0x30);
}

function testPriorities() {
  const cases = [
    // Mode E bytes: $FF = PF2, $55 = PF0, $00 = background.
    // AHRM 6.7 mode 0: PF2/PF3 mix with P2/P3 ($46 | $94).
    ["PRIOR=0 P2 over PF2 mixes", { data: 0xff, prior: 0x00, grafP2: 0xff }, 0xd6],
    // Mode 0: PF0/PF1 mix with P0/P1 ($21 | $22).
    ["PRIOR=0 P0 over PF0 mixes", { data: 0x55, prior: 0x00, grafP0: 0xff }, 0x23],
    // Mode 0: PF0/PF1 still win over P2/P3.
    ["PRIOR=0 PF0 hides P2", { data: 0x55, prior: 0x00, grafP2: 0xff }, 0x22],
    // Table 16: PRIOR[3:0]=0110 with PF01+P01 gives black.
    ["PRIOR=6 PF0 and P0 give black", { data: 0x55, prior: 0x06, grafP0: 0xff }, 0x00],
    ["PRIOR=1 P0 over PF0", { data: 0x55, prior: 0x01, grafP0: 0xff }, 0x21],
    ["PRIOR=4 PF0 over P0", { data: 0x55, prior: 0x04, grafP0: 0xff }, 0x22],
    // Multicolor players blend M0 and M1 too ($21 | $42).
    ["PRIOR=$20 M0+M1 blend", { data: 0x00, prior: 0x20, grafM: 0x0f }, 0x63],
    ["PRIOR=0 M0 hides M1", { data: 0x00, prior: 0x00, grafM: 0x0f }, 0x21],
    // The fifth player shows COLPF3 and beats the other playfields.
    ["PRIOR=$11 fifth player over PF0", { data: 0x55, prior: 0x11, grafM: 0x03 }, 0x44],
    // AHRM 6.8: the priority logic sees PF2 in hires modes, and the PF1
    // luminance lands on the 1-bits afterwards.
    ["PRIOR=4 text over P0 keeps the PF2 hue", { mode: 0x02, data: 0xff, prior: 0x04, grafP0: 0xff }, 0x9a],
    ["PRIOR=1 P0 lends its hue to the text", { mode: 0x02, data: 0xff, prior: 0x01, grafP0: 0xff }, 0x2a],
    ["PRIOR=0 P0 over hires background", { mode: 0x02, data: 0x00, prior: 0x00, grafP0: 0xff }, 0x21],
    // AHRM 6.9: in GTIA modes 9 and 11 the fifth player mixes with the pixel
    // as if PF3 replaced COLBK.
    ["mode 9 fifth player", { mode: 0x0f, data: 0x55, prior: 0x50, grafM: 0x03 }, 0x45],
    ["mode 11 fifth player", { mode: 0x0f, data: 0x33, prior: 0xd0, grafM: 0x03 }, 0x74],
    ["mode 11 fifth player on pixel 0", { mode: 0x0f, data: 0x00, prior: 0xd0, grafM: 0x03 }, 0x40],
  ];
  for (const [name, options, expected] of cases) {
    const color = drawObjects(options);
    assert.equal(color, expected, name + ": got $" + color.toString(16));
  }
}

function testGtiaModes() {
  const cases = [
    // name, instruction, data, PRIOR, HSCROL, color clock, color
    ["mode 9 first pixel", 0x0f, 0x1f, 0x40, 0, 0x30, 0x51],
    ["mode 9 second pixel", 0x0f, 0x1f, 0x40, 0, 0x32, 0x5f],
    ["mode 9 border", 0x0f, 0x1f, 0x40, 0, 0x2f, 0x50],
    ["mode 11 pixel", 0x0f, 0x20, 0xc0, 0, 0x30, 0x70],
    // AHRM 6.9: mode 10 lags by one color clock and has a P0 border.
    ["mode 10 border", 0x0f, 0x11, 0x80, 0, 0x2f, 0x32],
    ["mode 10 delay", 0x0f, 0x11, 0x80, 0, 0x30, 0x32],
    ["mode 10 pixel", 0x0f, 0x11, 0x80, 0, 0x31, 0x34],
    ["mode 10 last pixel", 0x0f, 0x11, 0x80, 0, 0xd0, 0x34],
    ["mode 10 right border", 0x0f, 0x11, 0x80, 0, 0xd1, 0x32],
    ["mode 10 playfield color", 0x0f, 0x44, 0x80, 0, 0x31, 0x22],
    ["mode 10 background", 0x0f, 0x88, 0x80, 0, 0x31, 0x50],
    // Mode E sends PF1 and background for %1000: background, not PF0.
    ["mode 10 over mode E", 0x0e, 0x88, 0x80, 0, 0x31, 0x50],
    ["mode 10 over mode E, PF0", 0x0e, 0x99, 0x80, 0, 0x31, 0x22],
    // Mode E codes: %11 becomes PF2, so the pixel is %1010.
    ["mode 9 over mode E", 0x0e, 0xff, 0x40, 0, 0x30, 0x5a],
    // An odd HSCROL mixes neighboring pixels: $1F1F shifted by two bits.
    ["mode 9 odd HSCROL", 0x1f, 0x1f, 0x40, 1, 0x40, 0x5c],
    ["mode 9 even HSCROL", 0x1f, 0x1f, 0x40, 2, 0x40, 0x5f],
  ];
  for (const [name, instruction, data, prior, hscrol, clock, expected] of cases) {
    prepare(instruction, data);
    sram[hw.IO_HSCROL] = hscrol;
    sram[hw.IO_COLPM0_TRIG2] = 0x32;
    sram[hw.IO_COLPM1_TRIG3] = 0x34;
    sram[hw.IO_COLBK] = 0x50;
    sram[hw.IO_PRIOR] = prior;
    drawLine();
    assert.equal(colorAt(clock), expected, name + ": got $" + colorAt(clock).toString(16));
  }

  // AHRM 6.8: once a GTIA mode was on, the rest of a mode F line shows as
  // lores with PF0-PF3 for the bit pairs.
  prepare(0x0f, 0xff);
  sram[hw.IO_PRIOR] = 0x40;
  drawWithWrite(hw.IO_PRIOR, 0x00, 65);
  assert.equal(colorAt(0x90), 0x44, "a GTIA mode ends hires for the line");
}

// AHRM 6.10, Table 18: a write on cycle 65 shows from $81 (colors), $82
// (priority), $83 (player graphics), $84 (GTIA mode) and $85 (position) on.
function testRegisterWritePositions() {
  function firstChange(address, value) {
    prepare(0x0e, 0x55);
    drawWithWrite(address, value, 65);
    let clock = 0x40;
    while (clock < 0xc0 && colorAt(clock) === 0x22) clock++;
    return clock;
  }
  assert.equal(firstChange(hw.IO_COLPF0, 0x66), 0x81, "color");
  assert.equal(firstChange(hw.IO_PRIOR, 0x40), 0x84, "GTIA mode");

  // A quad-width player across $82: PRIOR 1 to 4 hides it.
  prepare(0x0e, 0x55);
  sram[hw.IO_PRIOR] = 0x01;
  sram[hw.IO_COLPM0_TRIG2] = 0x34;
  sram[hw.IO_GRAFP0_P1PL] = 0xff;
  sram[hw.IO_SIZEP0_M0PL] = 0x03;
  sram[hw.IO_HPOSP0_M0PF] = 0x70;
  drawWithWrite(hw.IO_PRIOR, 0x04, 65);
  assert.deepEqual([colorAt(0x81), colorAt(0x82)], [0x34, 0x22], "priority");

  function playerShown(address, value, hpos, graf, clock) {
    prepare(0x00, 0);
    sram[hw.IO_COLPM0_TRIG2] = 0x34;
    sram[hw.IO_GRAFP0_P1PL] = graf;
    sram[hw.IO_HPOSP0_M0PF] = hpos;
    drawWithWrite(address, value, 65);
    return colorAt(clock) === 0x34;
  }
  const GRAF = hw.IO_GRAFP0_P1PL;
  const HPOS = hw.IO_HPOSP0_M0PF;
  assert.equal(playerShown(GRAF, 0x80, 0x82, 0x00, 0x82), false, "GRAFP0 at $82");
  assert.equal(playerShown(GRAF, 0x80, 0x83, 0x00, 0x83), true, "GRAFP0 at $83");
  assert.equal(playerShown(HPOS, 0x00, 0x84, 0x80, 0x84), true, "HPOSP0 away from $84");
  assert.equal(playerShown(HPOS, 0x00, 0x85, 0x80, 0x85), false, "HPOSP0 away from $85");
  assert.equal(playerShown(HPOS, 0x85, 0x00, 0x80, 0x85), true, "HPOSP0 to $85");
  assert.equal(playerShown(HPOS, 0x84, 0x00, 0x80, 0x84), false, "HPOSP0 to $84");
}

function testObjectShiftRegisters() {
  // AHRM 6.5: a second match while the image is still shifted out merges both.
  prepare(0x00, 0);
  sram[hw.IO_COLPM0_TRIG2] = 0x55;
  sram[hw.IO_GRAFP0_P1PL] = 0x81;
  sram[hw.IO_HPOSP0_M0PF] = 0x80;
  drawWithWrite(hw.IO_HPOSP0_M0PF, 0x86, 65); // matches again at $86
  const shown = [];
  for (let clock = 0x7f; clock < 0x92; clock++) {
    if (colorAt(clock) === 0x55) shown.push(clock);
  }
  assert.deepEqual(shown, [0x80, 0x86, 0x87, 0x8d]);

  // The registers run through blanking: a stuck size state fills the next line
  // until a match restarts it, even with empty graphics.
  prepare(0x00, 0);
  const gtia = ctx.ioData.gtiaOutput;
  sram[hw.IO_COLPM0_TRIG2] = 0x34;
  sram[hw.IO_SIZEP0_M0PL] = 0x02;
  sram[hw.IO_HPOSP0_M0PF] = 0xf0; // never matches
  gtia.positionsAndSizes[0] = 0xf0;
  gtia.positionsAndSizes[8] = 0x02;
  gtia.shift[0] = 0x80;
  gtia.shiftState[0] = 0x02;
  drawLine();
  assert.deepEqual([colorAt(0x40), colorAt(0xc0)], [0x34, 0x34], "locked shift register");
  ctx.ioData.displayListFetchCycle = ctx.ioData.clock;
  sram[hw.IO_HPOSP0_M0PF] = 0x80;
  drawLine();
  assert.deepEqual([colorAt(0x80), colorAt(0x81)], [0x34, 0x00], "a match releases it");
}

testPmgDmaLinesAndVdelay();
testPlayerLoadWithoutPlayerDma();
testVisibleArea();
testCollisionsOnlyInsideVisibleArea();
testPriorities();
testGtiaModes();
testRegisterWritePositions();
testObjectShiftRegisters();
console.log("gtia_rendering tests passed");
