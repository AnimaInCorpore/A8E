/* global console, require */

// AHRM 4.2, 4.4, 4.5, 4.7, 4.11: what the playfield modes show, and where.
// Mirrors antic_graphics_modes_probe.c.

const assert = require("node:assert/strict");
const { loadMachine, resetMachine, step } = require("./core_machine");

const machine = loadMachine({ clock: function () {} }); // keeps the CPU off the bus
const { ctx, hw } = machine;
const {
  CYCLES_PER_LINE,
  IO_CHACTL,
  IO_CHBASE,
  IO_COLBK,
  IO_COLPF0,
  IO_COLPF1,
  IO_COLPF2,
  IO_COLPF3,
  IO_DMACTL,
  IO_HSCROL,
  PIXELS_PER_LINE,
} = hw;

const LINE = 8;
const BAK = 0x10;
const PF0 = 0x22;
const PF1 = 0x3b;
const PF2 = 0xa0;
const PF3 = 0x44;
const TEXT = 0xab; // PF2 with the luminance of PF1

// Prepares a later scan line of a mode line, which shows the line buffer.
function prepare(instruction, bytes) {
  resetMachine(machine);
  const io = ctx.ioData;
  io.currentDisplayListCommand = instruction;
  io.nextDisplayListLine = LINE + 1;
  io.drawLine.playfieldLineBuffer.set(bytes);
  ctx.sram[IO_DMACTL] = 0x22;
  ctx.sram[IO_CHBASE] = 0x20;
  ctx.sram[IO_COLBK] = BAK;
  ctx.sram[IO_COLPF0] = PF0;
  ctx.sram[IO_COLPF1] = PF1;
  ctx.sram[IO_COLPF2] = PF2;
  ctx.sram[IO_COLPF3] = PF3;
}

function pixel(x) {
  return ctx.ioData.videoOut.pixels[LINE * PIXELS_PER_LINE + x];
}

// Checks [first, last, color] runs of the line, in pixels.
function assertRuns(runs, label) {
  for (const [first, last, color] of runs) {
    for (const x of [first, last]) {
      assert.equal(pixel(x), color, label + ": pixel " + x + " is $" + pixel(x).toString(16));
    }
  }
}

function testModesStartAtColorClock30() {
  const cases = [
    // mode, line buffer, character data, runs
    [0x02, [0x00], 0xf0, [[95, 95, BAK], [96, 99, TEXT], [100, 103, PF2], [416, 416, BAK]]],
    [0x03, [0x00], 0xf0, [[95, 95, BAK], [96, 99, TEXT], [100, 103, PF2]]],
    [0x04, [0x00], 0x1b, [[96, 97, BAK], [98, 99, PF0], [100, 101, PF1], [102, 103, PF2]]],
    [0x04, [0x80], 0x1b, [[96, 97, BAK], [98, 99, PF0], [100, 101, PF1], [102, 103, PF3]]],
    [0x05, [0x00], 0x1b, [[96, 97, BAK], [98, 99, PF0], [100, 101, PF1], [102, 103, PF2]]],
    [0x06, [0x00, 0x40, 0x80, 0xc0], 0x80, [
      [96, 97, PF0], [98, 111, BAK], [112, 113, PF1], [128, 129, PF2], [144, 145, PF3],
    ]],
    [0x07, [0x00], 0x80, [[95, 95, BAK], [96, 97, PF0], [98, 111, BAK]]],
    [0x08, [0x1b], 0, [[96, 103, BAK], [104, 111, PF0], [112, 119, PF1], [120, 127, PF2]]],
    [0x09, [0x40], 0, [[96, 99, BAK], [100, 103, PF0], [104, 127, BAK]]],
    [0x0a, [0x1b], 0, [[96, 99, BAK], [100, 103, PF0], [104, 107, PF1], [108, 111, PF2]]],
    [0x0b, [0x40], 0, [[96, 97, BAK], [98, 99, PF0], [100, 111, BAK]]],
    [0x0c, [0x40], 0, [[96, 97, BAK], [98, 99, PF0], [100, 111, BAK]]],
    [0x0d, [0x1b], 0, [[96, 97, BAK], [98, 99, PF0], [100, 101, PF1], [102, 103, PF2]]],
    [0x0e, [0x1b], 0, [[96, 97, BAK], [98, 99, PF0], [100, 101, PF1], [102, 103, PF2]]],
    [0x0f, [0xf5], 0, [[95, 95, BAK], [96, 99, TEXT], [100, 100, PF2], [101, 101, TEXT]]],
  ];
  for (const [mode, bytes, data, runs] of cases) {
    prepare(mode, bytes);
    // Characters 0 and $40 share their glyph in modes 6 and 7.
    ctx.ram[0x2000] = data;
    step(machine, CYCLES_PER_LINE);
    assertRuns(runs, "mode " + mode.toString(16));
  }
}

function testPlayfieldWidthsAndScrolling() {
  const cases = [
    // instruction, DMACTL, HSCROL, first and last playfield pixel, right border
    [0x0e, 0x21, 0, 128, 383, BAK],
    [0x0e, 0x22, 0, 96, 415, BAK],
    [0x0e, 0x23, 0, 88, 443, 0], // horizontal blank follows
    [0x1e, 0x21, 1, 128, 383, BAK], // scrolling moves the data, not the window
    [0x1e, 0x22, 6, 96, 415, BAK],
  ];
  for (const [instruction, dmactl, hscrol, first, last, border] of cases) {
    const label = "instruction $" + instruction.toString(16) + ", DMACTL $" + dmactl.toString(16);
    prepare(instruction, new Array(48).fill(0x55));
    ctx.sram[IO_DMACTL] = dmactl;
    ctx.sram[IO_HSCROL] = hscrol;
    step(machine, CYCLES_PER_LINE);
    assertRuns([[first - 1, first - 1, BAK], [first, last, PF0], [last + 1, last + 1, border]], label);
  }

  // One byte in the middle: each HSCROL step is one color clock to the right.
  for (const hscrol of [0, 1, 2, 7]) {
    const bytes = new Array(48).fill(0);
    bytes[24] = 0x40;
    prepare(0x1e, bytes);
    ctx.sram[IO_HSCROL] = hscrol;
    step(machine, CYCLES_PER_LINE);
    const x = 64 + 24 * 8 + 2 * hscrol;
    assertRuns([[x - 1, x - 1, BAK], [x, x + 1, PF0], [x + 2, x + 2, BAK]], "HSCROL " + hscrol);
  }

  // The view of the browser shows the whole normal playfield with a border.
  assert.equal(hw.VIEW_W, 336);
  assert.equal(hw.VIEW_X, 88);
}

function testMidLinePlayfieldWidth() {
  // AHRM 4.11: narrow to normal in mid-line extends the right side; turning
  // the playfield off shows the background at once.
  for (const [dmactl, color] of [[0x22, PF0], [0x20, BAK]]) {
    prepare(0x0e, new Array(48).fill(0x55));
    ctx.sram[IO_DMACTL] = 0x21;
    step(machine, 66);
    ctx.sram[IO_DMACTL] = dmactl;
    step(machine, CYCLES_PER_LINE - 66);
    assertRuns(
      [[2 * 0x38, 2 * 0x38, BAK], [2 * 0x40, 2 * 0x40, PF0], [2 * 0xb0, 2 * 0xb0, color], [2 * 0xc8, 2 * 0xc8, color]],
      "DMACTL $" + dmactl.toString(16),
    );
  }
}

function testMode2ExtendedRows() {
  // AHRM 4.7: on vertically extended mode 2 lines, rows 8-9 are blank except
  // for characters $60-$7F, and rows 10-15 repeat rows 2-7.
  const cases = [
    // mode, character, row counter, glyph row (-1: blank)
    [0x02, 0x00, 7, 7],
    [0x02, 0x00, 8, -1],
    [0x02, 0x61, 9, 1],
    [0x02, 0x00, 12, 4],
    [0x03, 0x00, 9, -1],
    [0x03, 0x61, 1, -1], // mode 3 moves the first two rows to the end
    [0x03, 0x61, 8, 0],
  ];
  for (const [mode, character, row, glyphRow] of cases) {
    prepare(mode, [character]);
    ctx.ioData.modeLineRowCounter = row;
    if (glyphRow >= 0) ctx.ram[0x2000 + 8 * character + glyphRow] = 0xff;
    else ctx.ram.fill(0xff, 0x2000, 0x2400);
    step(machine, CYCLES_PER_LINE);
    assert.equal(
      pixel(96),
      glyphRow >= 0 ? TEXT : PF2,
      "mode " + mode + ", character $" + character.toString(16) + ", row " + row,
    );
  }
}

function testChactlBlankAndInvert() {
  prepare(0x02, [0x80]);
  ctx.sram[IO_CHACTL] = 0x03;
  ctx.ram[0x2000] = 0xff;
  step(machine, CYCLES_PER_LINE);
  assert.equal(pixel(96), TEXT, "blank and invert show an inverted space");
}

function testChbaseWriteTakesTwoCycles(startCycle) {
  // AHRM 4.4. The data of character n is fetched on cycle 21 + 2n, and a write
  // on cycle 59 counts from cycle 61 on. Also with a clock beyond 32 bits,
  // which the machine reaches after about 20 minutes.
  prepare(0x02, []);
  ctx.ioData.clock = startCycle;
  ctx.ioData.displayListFetchCycle = startCycle;
  ctx.ram.fill(0xff, 0x2000, 0x2008);
  step(machine, 59);
  ctx.sram[IO_CHBASE] = 0x24;
  step(machine, CYCLES_PER_LINE - 59);
  assertRuns([[96 + 8 * 19, 96 + 8 * 19, TEXT], [96 + 8 * 20, 96 + 8 * 20, PF2]], "clock " + startCycle);
}

testModesStartAtColorClock30();
testPlayfieldWidthsAndScrolling();
testMidLinePlayfieldWidth();
testMode2ExtendedRows();
testChactlBlankAndInvert();
testChbaseWriteTakesTwoCycles(0);
testChbaseWriteTakesTwoCycles(114 * 2 ** 26);
console.log("playfield_rendering tests passed");
