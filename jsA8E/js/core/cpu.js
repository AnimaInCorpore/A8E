(function () {
  "use strict";

  // Port of the repo's 6502.c core. An instruction or interrupt sequence
  // begins on its first cycle and takes effect on its last one, where the 6502
  // does its register access.

  const FLAG_N = 0x80;
  const FLAG_V = 0x40;
  const FLAG_B = 0x10;
  const FLAG_D = 0x08;
  const FLAG_I = 0x04;
  const FLAG_Z = 0x02;
  const FLAG_C = 0x01;
  const FLAG_STACK_MASK = FLAG_N | FLAG_V | FLAG_D | FLAG_I | FLAG_Z | FLAG_C;
  const FLAG_NZ_MASK = FLAG_N | FLAG_Z;
  const ACCESS_MODE_FN = 0;
  const ACCESS_MODE_RAM = 1;
  const ACCESS_MODE_ROM = 2;
  const PENDING_NONE = 0;
  const PENDING_INSTRUCTION = 1;
  const PENDING_INTERRUPT = 2; // IRQ, NMI or BRK entry sequence
  const OPCODE_BRK = 0x00;
  const OPCODE_RTI = 0x40;
  const NMI_VECTOR = 0xfffa;
  const IRQ_VECTOR = 0xfffe;
  const INTERRUPT_CYCLES = 7;
  const CpuTables = window.A8ECpuTables;
  if (!CpuTables || !CpuTables.buildCodeTable) {
    throw new Error("A8ECpuTables is not loaded");
  }
  // BCD tables from 6502.c (kept for parity with the C code, though only small
  // parts are used after the newer decimal implementation was added upstream).
  const BCD_TO_BIN = (function () {
    const a = new Uint8Array(256);
    for (let i = 0; i < 256; i++) a[i] = 0;
    let n = 0;
    for (let tens = 0; tens < 10; tens++) {
      for (let ones = 0; ones < 10; ones++) {
        a[(tens << 4) | ones] = n++;
      }
    }
    return a;
  })();

  const BIN_TO_BCD = (function () {
    const a = new Uint8Array(100);
    for (let i = 0; i < 100; i++) {
      const tens = (i / 10) | 0;
      const ones = i % 10;
      a[i] = (tens << 4) | ones;
    }
    return a;
  })();

  function makeContext() {
    const ctx = {
      cpu: {
        a: 0,
        x: 0,
        y: 0,
        sp: 0,
        pc: 0,
        ps: 0,
      },
      ram: new Uint8Array(0x10000),
      sram: new Uint8Array(0x10000),
      accessFunctionList: new Array(0x10000),
      accessFunctionOverride: null,
      accessFunction: null,
      accessAddress: 0,
      accessMode: ACCESS_MODE_FN,
      pageCrossed: 0,
      cycleCounter: 0, // cycle after the pending instruction or stolen cycle
      pending: PENDING_NONE,
      nextPc: 0, // PC after the operand bytes; PC to push for an interrupt
      branchTaken: false,
      interruptPollCycle: 0, // cycles left when the interrupts are polled
      nextInterruptVector: 0, // interrupt accepted by the last poll, 0 if none
      interruptVector: 0,
      interruptBreakFlag: 0,
      // Cycles [start, end) with RDY pulled low by WSYNC.
      haltStartCycle: 0,
      haltEndCycle: 0,
      ioCycleTimedEventCycle: Infinity,
      ioMasterTimedEventCycle: Infinity,
      ioBeamTimedEventCycle: Infinity,
      ioCycleTimedEventFunction: null,
      nmiPending: 0,
      irqPending: 0,
      // Both inputs as they were in the previous cycle, which is what the CPU
      // acts on.
      nmiDetected: 0,
      irqDetected: 0,
      halted: 0, // set by a KIL opcode; only a reset clears it
      breakRun: false,
      instructionCounter: 0,
      stopAtInstruction: -1, // instructionCounter value to stop at, for stepping
      currentInstructionPc: 0,
      currentOpcode: 0,
      currentInstructionCycle: 0, // its first cycle
      memoryWriteHook: null,
      instructionTraceHook: null,
      illegalOpcodeHook: null,
      // Set by outside modules (Atari IO).
      ioData: null,
      // PC hooks: address -> function(ctx).  Return true to skip normal execution.
      pcHooks: Object.create(null),
    };

    for (let i = 0; i < 0x10000; i++) ctx.accessFunctionList[i] = ramAccess;
    return ctx;
  }

  function getPs(ctx) {
    return (ctx.cpu.ps | 0x20) & 0xff;
  }

  function getPsWithB(ctx, breakFlag) {
    let cPs = getPs(ctx) & ~FLAG_B;
    if (breakFlag) cPs |= FLAG_B;
    return cPs & 0xff;
  }

  function setPs(ctx, cPs) {
    // B is ignored when pulling from stack.
    ctx.cpu.ps = (ctx.cpu.ps & FLAG_B) | (cPs & FLAG_STACK_MASK);
  }

  function hasFlag(ps, flag) {
    return (ps & flag) !== 0;
  }

  function setFlag(ps, flag, enabled) {
    return enabled ? ps | flag : ps & ~flag;
  }

  function setZNBits(ps, value) {
    const v = value & 0xff;
    ps &= ~FLAG_NZ_MASK;
    ps |= v & FLAG_N;
    if (v === 0) ps |= FLAG_Z;
    return ps;
  }

  function setCompare(ps, left, right) {
    const lhs = left & 0xff;
    const rhs = right & 0xff;
    const diff = (lhs - rhs) & 0xff;
    ps = setFlag(ps, FLAG_C, lhs >= rhs);
    ps = setFlag(ps, FLAG_Z, diff === 0);
    ps = (ps & ~FLAG_N) | (diff & FLAG_N);
    return ps;
  }

  function beginInterrupt(ctx, vector, breakFlag, pcToPush) {
    ctx.pending = PENDING_INTERRUPT;
    ctx.interruptVector = vector;
    ctx.interruptBreakFlag = breakFlag;
    ctx.nextPc = pcToPush & 0xffff;
    ctx.cycleCounter += INTERRUPT_CYCLES;
  }

  function completeInterrupt(ctx) {
    const cpu = ctx.cpu;
    const vector = ctx.interruptVector;
    // Stack always in RAM ($0100-$01FF).
    writeRam(ctx, 0x100 + cpu.sp, (ctx.nextPc >> 8) & 0xff);
    cpu.sp = (cpu.sp - 1) & 0xff;
    writeRam(ctx, 0x100 + cpu.sp, ctx.nextPc & 0xff);
    cpu.sp = (cpu.sp - 1) & 0xff;
    writeRam(ctx, 0x100 + cpu.sp, getPsWithB(ctx, ctx.interruptBreakFlag));
    cpu.sp = (cpu.sp - 1) & 0xff;

    cpu.ps |= FLAG_I;
    cpu.pc = ctx.ram[vector] | (ctx.ram[vector + 1] << 8);
  }

  function accumulatorAccess(ctx, value) {
    if (value != null) ctx.cpu.a = value & 0xff;
    return ctx.cpu.a & 0xff;
  }

  function ramAccess(ctx, value) {
    const addr = ctx.accessAddress & 0xffff;
    if (value != null) writeRam(ctx, addr, value & 0xff);
    return ctx.ram[addr] & 0xff;
  }

  function writeRam(ctx, addr, value) {
    const a = addr & 0xffff;
    const v = value & 0xff;
    ctx.ram[a] = v;
    const hook = ctx.memoryWriteHook;
    if (typeof hook === "function") {
      hook(
        a,
        v,
        ctx.cycleCounter >>> 0,
        ctx.instructionCounter >>> 0,
        ctx.currentInstructionPc & 0xffff,
        ctx.currentOpcode & 0xff,
        ctx,
      );
    }
    return v;
  }

  function romAccess(ctx, value) {
    void value;
    return ctx.ram[ctx.accessAddress & 0xffff] & 0xff;
  }

  function setRom(ctx, start, end) {
    for (let a = start & 0xffff; a <= (end & 0xffff); a++)
      {ctx.accessFunctionList[a] = romAccess;}
  }

  function setRam(ctx, start, end) {
    for (let a = start & 0xffff; a <= (end & 0xffff); a++)
      {ctx.accessFunctionList[a] = ramAccess;}
  }

  function setIo(ctx, address, fn) {
    ctx.accessFunctionList[address & 0xffff] = fn;
  }

  function nmi(ctx) {
    // NMI is edge-driven; keep one pending request instead of re-entering
    // immediately from nested timed events.
    ctx.nmiPending = 1;
  }

  // Polls the interrupt inputs and remembers what follows the instruction.
  // The NMI is edge-triggered and independent of I (AHRM 3.4): each latched
  // edge is serviced once, even inside a running NMI handler, so a VBI can
  // interrupt a long DLI and a handler that exits without RTI does not block
  // later NMIs. The IRQ line is level-triggered (AHRM 5.7): POKEY keeps it
  // asserted until the pending status is cleared, so the handler cannot
  // re-enter while I is set and runs again after RTI if the source was not
  // acknowledged.
  function pollInterrupts(ctx, irqDisabled) {
    if (ctx.nmiDetected) {
      ctx.nmiPending = 0;
      ctx.nextInterruptVector = NMI_VECTOR;
    } else if (ctx.irqDetected && !irqDisabled) {
      ctx.nextInterruptVector = IRQ_VECTOR;
    }
  }

  function reset(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = 0xfd;
    // Reset sets I but leaves D alone on the NMOS 6502 (AHRM 3.1).
    cpu.ps = (cpu.ps | FLAG_I) & ~FLAG_B;
    ctx.pending = PENDING_NONE;
    ctx.nextInterruptVector = 0;
    ctx.haltEndCycle = 0;
    ctx.nmiPending = 0;
    ctx.nmiDetected = 0;
    ctx.halted = 0;
    cpu.pc = ctx.ram[0xfffc] | (ctx.ram[0xfffd] << 8);
    ctx.cycleCounter += 7;
  }

  // Addressing modes
  function amImplicit(ctx) {
    ctx.accessFunctionOverride = ramAccess;
    ctx.accessAddress = 0;
  }
  function amImmediate(ctx) {
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = ctx.cpu.pc & 0xffff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
  }
  function amAbsolute(ctx) {
    const lo = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const hi = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = lo | (hi << 8);
  }
  function amZeroPage(ctx) {
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
  }
  function amAccumulator(ctx) {
    ctx.accessFunctionOverride = accumulatorAccess;
    ctx.accessAddress = 0;
  }
  function amIndexedIndirect(ctx) {
    const zp = (ctx.ram[ctx.cpu.pc & 0xffff] + ctx.cpu.x) & 0xff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = ctx.ram[zp] | (ctx.ram[(zp + 1) & 0xff] << 8);
  }
  function amIndirectIndexed(ctx) {
    const zp = ctx.ram[ctx.cpu.pc & 0xffff] & 0xff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const base = ctx.ram[zp] | (ctx.ram[(zp + 1) & 0xff] << 8);
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = (base + ctx.cpu.y) & 0xffff;
    ctx.pageCrossed = ~~((base & 0xff00) !== (ctx.accessAddress & 0xff00));
  }
  function amZeroPageX(ctx) {
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = (ctx.ram[ctx.cpu.pc & 0xffff] + ctx.cpu.x) & 0xff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
  }
  function amZeroPageY(ctx) {
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = (ctx.ram[ctx.cpu.pc & 0xffff] + ctx.cpu.y) & 0xff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
  }
  function amAbsoluteX(ctx) {
    const lo = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const hi = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const base = lo | (hi << 8);
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = (base + ctx.cpu.x) & 0xffff;
    ctx.pageCrossed = ~~((base & 0xff00) !== (ctx.accessAddress & 0xff00));
  }
  function amAbsoluteY(ctx) {
    const lo = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const hi = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const base = lo | (hi << 8);
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = (base + ctx.cpu.y) & 0xffff;
    ctx.pageCrossed = ~~((base & 0xff00) !== (ctx.accessAddress & 0xff00));
  }
  function amRelative(ctx) {
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = ctx.cpu.pc & 0xffff;
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
  }
  function amIndirect(ctx) {
    const lo = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const hi = ctx.ram[ctx.cpu.pc & 0xffff];
    ctx.cpu.pc = (ctx.cpu.pc + 1) & 0xffff;
    const ptr = lo | (hi << 8);
    // 6502 page wrap bug preserved (matches C).
    const ptrHiAddr = (ptr & 0xff00) | ((ptr + 1) & 0x00ff);
    ctx.accessFunctionOverride = null;
    ctx.accessAddress = ctx.ram[ptr] | (ctx.ram[ptrHiAddr] << 8);
  }

  const ADDRESS_FUNCS = [
    amImmediate,
    amAbsolute,
    amZeroPage,
    amAccumulator,
    amImplicit,
    amIndexedIndirect,
    amIndirectIndexed,
    amZeroPageX,
    amZeroPageY,
    amAbsoluteX,
    amAbsoluteY,
    amRelative,
    amIndirect,
  ];

  // Helpers for operations
  function selectAccess(ctx, accessFn) {
    ctx.accessFunction = null;
    if (accessFn === ramAccess) {
      ctx.accessMode = ACCESS_MODE_RAM;
    } else if (accessFn === romAccess) {
      ctx.accessMode = ACCESS_MODE_ROM;
    } else {
      ctx.accessMode = ACCESS_MODE_FN;
      ctx.accessFunction = accessFn;
    }
  }
  function readAccess(ctx) {
    const addr = ctx.accessAddress & 0xffff;
    if (ctx.accessMode === ACCESS_MODE_RAM || ctx.accessMode === ACCESS_MODE_ROM) {
      return ctx.ram[addr] & 0xff;
    }
    return ctx.accessFunction(ctx, null) & 0xff;
  }
  function writeAccess(ctx, value) {
    const addr = ctx.accessAddress & 0xffff;
    const v = value & 0xff;
    if (ctx.accessMode === ACCESS_MODE_RAM) {
      writeRam(ctx, addr, v);
      return v;
    }
    if (ctx.accessMode === ACCESS_MODE_ROM) {
      return ctx.ram[addr] & 0xff;
    }
    return ctx.accessFunction(ctx, v) & 0xff;
  }
  function setZN(ctx, value) {
    ctx.cpu.ps = setZNBits(ctx.cpu.ps, value);
  }
  function signed8(x) {
    x &= 0xff;
    return x & 0x80 ? x - 256 : x;
  }

  function adcValue(ctx, value) {
    const cpu = ctx.cpu;
    let ps = cpu.ps;
    value &= 0xff;
    if (hasFlag(ps, FLAG_D)) {
      // NMOS 6502 decimal ADC (AHRM 3.2): the low nibble is corrected first and
      // its carry propagated; N and V come from that intermediate sum before the
      // high nibble is corrected, and Z comes from the binary sum. No extra
      // cycle is taken (that is 65C02 behavior).
      const a = cpu.a & 0xff;
      const carryIn = ~~hasFlag(ps, FLAG_C);
      let low = (a & 0x0f) + (value & 0x0f) + carryIn;
      if (low >= 0x0a) low = ((low + 0x06) & 0x0f) + 0x10;
      let sum = (a & 0xf0) + (value & 0xf0) + low;
      const signedSum = signed8(a & 0xf0) + signed8(value & 0xf0) + low;

      ps = setFlag(ps, FLAG_N, sum & 0x80);
      ps = setFlag(ps, FLAG_V, signedSum < -128 || signedSum > 127);
      ps = setFlag(ps, FLAG_Z, ((a + value + carryIn) & 0xff) === 0);
      if (sum >= 0xa0) sum += 0x60;
      ps = setFlag(ps, FLAG_C, sum >= 0x100);
      cpu.a = sum & 0xff;
    } else {
      const s = (cpu.a & 0xff) + value + ~~hasFlag(ps, FLAG_C);
      ps = setFlag(
        ps,
        FLAG_V,
        ((cpu.a ^ value) & 0x80) === 0 && ((cpu.a ^ s) & 0x80) !== 0,
      );
      cpu.a = s & 0xff;
      ps = setFlag(ps, FLAG_C, (s & 0x100) !== 0);
      ps = setZNBits(ps, cpu.a);
    }
    cpu.ps = ps;
  }

  function sbcValue(ctx, value) {
    const cpu = ctx.cpu;
    let ps = cpu.ps;
    value &= 0xff;
    if (hasFlag(ps, FLAG_D)) {
      // NMOS 6502 decimal SBC: all flags are those of the binary subtraction;
      // the result corrects the low nibble first, then the high nibble.
      const a = cpu.a & 0xff;
      const carryIn = ~~hasFlag(ps, FLAG_C);
      const diff = a - value - (1 - carryIn);
      const bin = diff & 0xff;
      ps = setFlag(ps, FLAG_V, ((a ^ bin) & (a ^ value) & 0x80) !== 0);
      ps = setFlag(ps, FLAG_C, (diff & 0x100) === 0); // carry==1 means no borrow
      ps = setZNBits(ps, bin);

      let low = (a & 0x0f) - (value & 0x0f) + carryIn - 1;
      if (low < 0) low = ((low - 0x06) & 0x0f) - 0x10;
      let result = (a & 0xf0) - (value & 0xf0) + low;
      if (result < 0) result -= 0x60;
      cpu.a = result & 0xff;
    } else {
      const a2 = cpu.a & 0xff;
      const d2 = a2 - value - (1 ^ ~~hasFlag(ps, FLAG_C));
      const res = d2 & 0xff;
      ps = setFlag(ps, FLAG_V, ((a2 ^ res) & (a2 ^ value) & 0x80) !== 0);
      cpu.a = res;
      ps = setFlag(ps, FLAG_C, (d2 & 0x100) === 0);
      ps = setZNBits(ps, cpu.a);
    }
    cpu.ps = ps;
  }

  // Opcode implementations (order matches 6502.c m_a6502OpcodeFunctionList)
  function opLDA(ctx) {
    ctx.cpu.a = readAccess(ctx);
    setZN(ctx, ctx.cpu.a);
  }
  function opLDX(ctx) {
    ctx.cpu.x = readAccess(ctx);
    setZN(ctx, ctx.cpu.x);
  }
  function opLDY(ctx) {
    ctx.cpu.y = readAccess(ctx);
    setZN(ctx, ctx.cpu.y);
  }
  function opSTA(ctx) {
    writeAccess(ctx, ctx.cpu.a);
  }
  function opSTX(ctx) {
    writeAccess(ctx, ctx.cpu.x);
  }
  function opSTY(ctx) {
    writeAccess(ctx, ctx.cpu.y);
  }
  function opTAX(ctx) {
    ctx.cpu.x = ctx.cpu.a & 0xff;
    setZN(ctx, ctx.cpu.x);
  }
  function opTAY(ctx) {
    ctx.cpu.y = ctx.cpu.a & 0xff;
    setZN(ctx, ctx.cpu.y);
  }
  function opTSX(ctx) {
    ctx.cpu.x = ctx.cpu.sp & 0xff;
    setZN(ctx, ctx.cpu.x);
  }
  function opTXA(ctx) {
    ctx.cpu.a = ctx.cpu.x & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opTXS(ctx) {
    ctx.cpu.sp = ctx.cpu.x & 0xff;
  }
  function opTYA(ctx) {
    ctx.cpu.a = ctx.cpu.y & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opADC(ctx) {
    adcValue(ctx, readAccess(ctx));
  }
  function opAND(ctx) {
    ctx.cpu.a = ctx.cpu.a & readAccess(ctx) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opEOR(ctx) {
    ctx.cpu.a = (ctx.cpu.a ^ readAccess(ctx)) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opORA(ctx) {
    ctx.cpu.a = (ctx.cpu.a | readAccess(ctx)) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opSBC(ctx) {
    sbcValue(ctx, readAccess(ctx));
  }
  // Read-modify-write opcodes take flags (and the ALU input of the merged
  // undocumented ones) from the computed value, not from a read-back, so a
  // write to ROM or a write-only I/O register still sets them correctly.
  function opDEC(ctx) {
    const v = (readAccess(ctx) - 1) & 0xff;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opDEX(ctx) {
    ctx.cpu.x = (ctx.cpu.x - 1) & 0xff;
    setZN(ctx, ctx.cpu.x);
  }
  function opDEY(ctx) {
    ctx.cpu.y = (ctx.cpu.y - 1) & 0xff;
    setZN(ctx, ctx.cpu.y);
  }
  function opINC(ctx) {
    const v = (readAccess(ctx) + 1) & 0xff;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opINX(ctx) {
    ctx.cpu.x = (ctx.cpu.x + 1) & 0xff;
    setZN(ctx, ctx.cpu.x);
  }
  function opINY(ctx) {
    ctx.cpu.y = (ctx.cpu.y + 1) & 0xff;
    setZN(ctx, ctx.cpu.y);
  }
  function opASL(ctx) {
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x80);
    v = (v << 1) & 0xff;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opLSR(ctx) {
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x01);
    v = (v >> 1) & 0xff;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opROL(ctx) {
    const oldCarry = ~~hasFlag(ctx.cpu.ps, FLAG_C);
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x80);
    v = ((v << 1) & 0xff) | oldCarry;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opROR(ctx) {
    const oldCarry = ~~hasFlag(ctx.cpu.ps, FLAG_C);
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x01);
    v = (v >> 1) & 0xff;
    if (oldCarry) v |= 0x80;
    writeAccess(ctx, v);
    setZN(ctx, v);
  }
  function opBIT(ctx) {
    const cpu = ctx.cpu;
    const v = readAccess(ctx);
    let ps = cpu.ps;
    ps = setFlag(ps, FLAG_Z, (v & cpu.a) === 0);
    ps = (ps & ~(FLAG_V | FLAG_N)) | (v & (FLAG_V | FLAG_N));
    cpu.ps = ps;
  }
  function opCMP(ctx) {
    const cpu = ctx.cpu;
    const v = readAccess(ctx);
    cpu.ps = setCompare(cpu.ps, cpu.a, v);
  }
  function opCPX(ctx) {
    const cpu = ctx.cpu;
    const v = readAccess(ctx);
    cpu.ps = setCompare(cpu.ps, cpu.x, v);
  }
  function opCPY(ctx) {
    const cpu = ctx.cpu;
    const v = readAccess(ctx);
    cpu.ps = setCompare(cpu.ps, cpu.y, v);
  }
  function opBranch(ctx) {
    if (ctx.branchTaken) {
      ctx.cpu.pc = (ctx.cpu.pc + signed8(readAccess(ctx))) & 0xffff;
    }
  }
  function opBRK() {
    // Runs as an interrupt sequence, see begin().
  }
  function opJMP(ctx) {
    ctx.cpu.pc = ctx.accessAddress & 0xffff;
  }
  function opJSR(ctx) {
    const cpu = ctx.cpu;
    const ret = (cpu.pc - 1) & 0xffff;
    writeRam(ctx, 0x100 + cpu.sp, (ret >> 8) & 0xff);
    cpu.sp = (cpu.sp - 1) & 0xff;
    writeRam(ctx, 0x100 + cpu.sp, ret & 0xff);
    cpu.sp = (cpu.sp - 1) & 0xff;
    cpu.pc = ctx.accessAddress & 0xffff;
  }
  function opNOP(ctx) {
    void ctx;
    // no-op
    return;
  }
  function opRTI(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = (cpu.sp + 1) & 0xff;
    setPs(ctx, ctx.ram[0x100 + cpu.sp]);
    cpu.sp = (cpu.sp + 1) & 0xff;
    cpu.pc = ctx.ram[0x100 + cpu.sp] & 0xff;
    cpu.sp = (cpu.sp + 1) & 0xff;
    cpu.pc |= (ctx.ram[0x100 + cpu.sp] & 0xff) << 8;
  }
  function opRTS(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = (cpu.sp + 1) & 0xff;
    cpu.pc = ctx.ram[0x100 + cpu.sp] & 0xff;
    cpu.sp = (cpu.sp + 1) & 0xff;
    cpu.pc |= (ctx.ram[0x100 + cpu.sp] & 0xff) << 8;
    cpu.pc = (cpu.pc + 1) & 0xffff;
  }
  function opCLC(ctx) {
    ctx.cpu.ps &= ~FLAG_C;
  }
  function opCLD(ctx) {
    ctx.cpu.ps &= ~FLAG_D;
  }
  function opCLI(ctx) {
    ctx.cpu.ps &= ~FLAG_I;
  }
  function opCLV(ctx) {
    ctx.cpu.ps &= ~FLAG_V;
  }
  function opSEC(ctx) {
    ctx.cpu.ps |= FLAG_C;
  }
  function opSED(ctx) {
    ctx.cpu.ps |= FLAG_D;
  }
  function opSEI(ctx) {
    ctx.cpu.ps |= FLAG_I;
  }
  function opPHA(ctx) {
    const cpu = ctx.cpu;
    writeRam(ctx, 0x100 + cpu.sp, cpu.a & 0xff);
    cpu.sp = (cpu.sp - 1) & 0xff;
  }
  function opPHP(ctx) {
    const cpu = ctx.cpu;
    writeRam(ctx, 0x100 + cpu.sp, getPsWithB(ctx, 1));
    cpu.sp = (cpu.sp - 1) & 0xff;
  }
  function opPLA(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = (cpu.sp + 1) & 0xff;
    cpu.a = ctx.ram[0x100 + cpu.sp] & 0xff;
    setZN(ctx, cpu.a);
  }
  function opPLP(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = (cpu.sp + 1) & 0xff;
    setPs(ctx, ctx.ram[0x100 + cpu.sp] & 0xff);
  }
  function opXXX(ctx) {
    void ctx;
    // Compatibility fallback: treat unknown opcodes as NOP.
    // This avoids hard crashes on software that executes rare/unstable opcodes.
    return;
  }
  // KIL/JAM: lock up until reset (AHRM 3.5). PC stays on the opcode for debugging.
  function opKIL(ctx) {
    ctx.cpu.pc = (ctx.cpu.pc - 1) & 0xffff;
    ctx.halted = 1;
  }
  function opLAX(ctx) {
    const v = readAccess(ctx);
    ctx.cpu.a = v;
    ctx.cpu.x = v;
    setZN(ctx, v);
  }
  function opSLO(ctx) {
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x80);
    v = (v << 1) & 0xff;
    writeAccess(ctx, v);
    ctx.cpu.a = (ctx.cpu.a | v) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  // Fake6502-compatible LXA form; AHRM marks $AB as unstable.
  function opLXA(ctx) {
    ctx.cpu.a = ((ctx.cpu.a | 0xee) & readAccess(ctx)) & 0xff;
    ctx.cpu.x = ctx.cpu.a;
    setZN(ctx, ctx.cpu.a);
  }
  function opAAX(ctx) {
    writeAccess(ctx, ctx.cpu.x & ctx.cpu.a);
  }
  function opDOP(ctx) {
    readAccess(ctx);
  }
  // NOP abs and NOP abs,X read like LDA, including the page-cross cycle (AHRM 3.5).
  function opTOP(ctx) {
    readAccess(ctx);
  }
  function opASR(ctx) {
    ctx.cpu.a = ctx.cpu.a & readAccess(ctx) & 0xff;
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, ctx.cpu.a & 0x01);
    ctx.cpu.a = (ctx.cpu.a >> 1) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opISC(ctx) {
    const v = (readAccess(ctx) + 1) & 0xff;
    writeAccess(ctx, v);
    sbcValue(ctx, v);
  }
  function opSRE(ctx) {
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x01);
    v = (v >> 1) & 0xff;
    writeAccess(ctx, v);
    ctx.cpu.a = (ctx.cpu.a ^ v) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opRLA(ctx) {
    const oldCarry = ~~hasFlag(ctx.cpu.ps, FLAG_C);
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x80);
    v = ((v << 1) & 0xff) | oldCarry;
    writeAccess(ctx, v);
    ctx.cpu.a = ctx.cpu.a & v & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opAAC(ctx) {
    ctx.cpu.a = ctx.cpu.a & readAccess(ctx) & 0xff;
    setZN(ctx, ctx.cpu.a);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, hasFlag(ctx.cpu.ps, FLAG_N));
  }
  // Fake6502-compatible ANE form; AHRM marks $8B as unstable.
  function opANE(ctx) {
    ctx.cpu.a = ((ctx.cpu.a | 0xef) & ctx.cpu.x & readAccess(ctx)) & 0xff;
    setZN(ctx, ctx.cpu.a);
  }
  function opDCP(ctx) {
    const cpu = ctx.cpu;
    const v = (readAccess(ctx) - 1) & 0xff;
    writeAccess(ctx, v);
    cpu.ps = setCompare(cpu.ps, cpu.a, v);
  }
  function opRRA(ctx) {
    const oldCarry = ~~hasFlag(ctx.cpu.ps, FLAG_C);
    let v = readAccess(ctx);
    ctx.cpu.ps = setFlag(ctx.cpu.ps, FLAG_C, v & 0x01);
    v = (v >> 1) & 0xff;
    if (oldCarry) v |= 0x80;
    writeAccess(ctx, v);
    adcValue(ctx, v);
  }
  function opSBX(ctx) {
    const cpu = ctx.cpu;
    const base = (cpu.a & cpu.x) & 0xff;
    const imm = readAccess(ctx) & 0xff;
    cpu.ps = setCompare(cpu.ps, base, imm);
    cpu.x = (base - imm) & 0xff;
  }
  function opARR(ctx) {
    const cpu = ctx.cpu;
    const operand = readAccess(ctx) & 0xff;
    const carryIn = hasFlag(cpu.ps, FLAG_C) ? 1 : 0;
    const input = (cpu.a & operand) & 0xff;

    cpu.a = ((input >> 1) | (carryIn << 7)) & 0xff;
    setZN(ctx, cpu.a);

    if (!hasFlag(cpu.ps, FLAG_D)) {
      cpu.ps = setFlag(cpu.ps, FLAG_C, cpu.a & 0x40);
      cpu.ps = setFlag(cpu.ps, FLAG_V, ((cpu.a ^ (cpu.a << 1)) & 0x40) !== 0);
    } else {
      cpu.ps = setFlag(cpu.ps, FLAG_V, ((cpu.a ^ input) & 0x40) !== 0);
      if (((input & 0x0f) + (input & 0x01)) > 0x05) {
        cpu.a = (cpu.a & 0xf0) | ((cpu.a + 0x06) & 0x0f);
      }
      if ((input + (input & 0x10)) >= 0x60) {
        cpu.a = (cpu.a + 0x60) & 0xff;
        cpu.ps = setFlag(cpu.ps, FLAG_C, true);
      } else {
        cpu.ps = setFlag(cpu.ps, FLAG_C, false);
      }
    }
  }
  function opLAS(ctx) {
    const cpu = ctx.cpu;
    const value = readAccess(ctx) & cpu.sp;
    cpu.sp = cpu.a = cpu.x = value & 0xff;
    setZN(ctx, value);
  }
  // SHA/SHX/SHY/TAS store (value AND (base address high byte + 1)), where the
  // base is the address before indexing. On a page crossing the stored value
  // also replaces the address high byte (AHRM 3.5). The memory access is
  // dispatched on that final address so ROM and I/O handling apply.
  function storeAndHigh(ctx, value, index) {
    const base = (ctx.accessAddress - index) & 0xffff;
    const v = value & (((base >> 8) + 1) & 0xff);
    if ((base & 0xff) + index > 0xff) {
      ctx.accessAddress = (ctx.accessAddress & 0xff) | (v << 8);
      selectAccess(ctx, ctx.accessFunctionList[ctx.accessAddress]);
    }
    writeAccess(ctx, v);
  }
  function opSHA(ctx) {
    storeAndHigh(ctx, ctx.cpu.a & ctx.cpu.x, ctx.cpu.y);
  }
  function opSHX(ctx) {
    storeAndHigh(ctx, ctx.cpu.x, ctx.cpu.y);
  }
  function opSHY(ctx) {
    storeAndHigh(ctx, ctx.cpu.y, ctx.cpu.x);
  }
  // TAS/SHS: S = A AND X, then store like SHA.
  function opTAS(ctx) {
    const cpu = ctx.cpu;
    cpu.sp = (cpu.a & cpu.x) & 0xff;
    storeAndHigh(ctx, cpu.sp, cpu.y);
  }

  const OPCODE_FUNCS = [
    opLDA,
    opLDX,
    opLDY,
    opSTA,
    opSTX,
    opSTY,
    opTAX,
    opTAY,
    opTSX,
    opTXA,
    opTXS,
    opTYA,
    opADC,
    opAND,
    opEOR,
    opORA,
    opSBC,
    opDEC,
    opDEX,
    opDEY,
    opINC,
    opINX,
    opINY,
    opASL,
    opLSR,
    opROL,
    opROR,
    opBIT,
    opCMP,
    opCPX,
    opCPY,
    opBranch, // BCC
    opBranch, // BCS
    opBranch, // BEQ
    opBranch, // BMI
    opBranch, // BNE
    opBranch, // BPL
    opBranch, // BVC
    opBranch, // BVS
    opBRK,
    opJMP,
    opJSR,
    opNOP,
    opRTI,
    opRTS,
    opCLC,
    opCLD,
    opCLI,
    opCLV,
    opSEC,
    opSED,
    opSEI,
    opPHA,
    opPHP,
    opPLA,
    opPLP,
    opXXX,
    opLAX,
    opSLO,
    opLXA,
    opAAX,
    opDOP,
    opTOP,
    opASR,
    opISC,
    opSRE,
    opRLA,
    opAAC,
    opANE,
    opDCP,
    opRRA,
    opSBX,
    opARR,
    opLAS,
    opSHA,
    opSHX,
    opSHY,
    opTAS,
    opKIL,
  ];
  const AT_INDIRECT_INDEXED = 6;
  const AT_RELATIVE = 11;
  const CODE_TABLE = CpuTables.buildCodeTable();
  const OPCODE_ADDRESS_FUNCS = new Array(256);
  const OPCODE_EXEC_FUNCS = new Array(256);
  const OPCODE_BASE_CYCLES = new Uint8Array(256);
  const OPCODE_IS_UNSUPPORTED = new Uint8Array(256);
  const OPCODE_IS_BRANCH = new Uint8Array(256);
  // Indexed reads need another cycle when the index crosses a page; stores and
  // read-modify-write instructions always take it (AHRM 3.5).
  const OPCODE_PAGE_CROSS_CYCLE = new Uint8Array(256);

  for (let i = 0; i < 256; i++) {
    const meta = CODE_TABLE[i];
    OPCODE_ADDRESS_FUNCS[i] = ADDRESS_FUNCS[meta.addressType];
    OPCODE_EXEC_FUNCS[i] = OPCODE_FUNCS[meta.opcodeId];
    OPCODE_BASE_CYCLES[i] = meta.cycles & 0xff;
    OPCODE_IS_BRANCH[i] = meta.addressType === AT_RELATIVE ? 1 : 0;
    OPCODE_PAGE_CROSS_CYCLE[i] =
      meta.cycles === (meta.addressType === AT_INDIRECT_INDEXED ? 5 : 4) ? 1 : 0;
    // KIL (78) jams the CPU like real hardware; the fault hook still reports it
    // so debuggers and the automation layer can detect the crash.
    OPCODE_IS_UNSUPPORTED[i] = meta.opcodeId === 56 || meta.opcodeId === 78 ? 1 : 0;
  }

  function onIllegalOpcode(ctx, opcode) {
    if (!OPCODE_IS_UNSUPPORTED[opcode & 0xff]) return false;
    const hook = ctx.illegalOpcodeHook;
    if (typeof hook !== "function") return false;
    hook(
      {
        opcode: opcode & 0xff,
        pc: ctx.cpu.pc & 0xffff,
        a: ctx.cpu.a & 0xff,
        x: ctx.cpu.x & 0xff,
        y: ctx.cpu.y & 0xff,
        sp: ctx.cpu.sp & 0xff,
        p: getPs(ctx) & 0xff,
        cycles: ctx.cycleCounter >>> 0,
      },
      ctx,
    );
    return !!ctx.breakRun;
  }

  // Branch opcodes are %ffv10000: ff selects the flag, v the value it must have.
  const BRANCH_FLAGS = [FLAG_N, FLAG_V, FLAG_C, FLAG_Z];

  function isBranchTaken(ps, opcode) {
    return hasFlag(ps, BRANCH_FLAGS[opcode >> 6]) === ((opcode & 0x20) !== 0);
  }

  // Decodes the instruction at PC and returns its cycles. PC keeps pointing at
  // the opcode until the instruction completes.
  function decodeInstruction(ctx) {
    const cpu = ctx.cpu;
    const pc = cpu.pc & 0xffff;
    const opcode = ctx.ram[pc] & 0xff;
    let cycles = OPCODE_BASE_CYCLES[opcode];

    ctx.pending = PENDING_INSTRUCTION;
    ctx.currentInstructionPc = pc;
    ctx.currentOpcode = opcode;
    ctx.accessFunctionOverride = null;
    ctx.accessFunction = null;
    ctx.accessMode = ACCESS_MODE_FN;
    ctx.pageCrossed = 0;
    ctx.branchTaken = false;
    ctx.interruptPollCycle = 1;

    cpu.pc = (pc + 1) & 0xffff;
    OPCODE_ADDRESS_FUNCS[opcode](ctx);
    ctx.nextPc = cpu.pc;
    cpu.pc = pc;

    if (ctx.accessFunctionOverride) {
      ctx.accessFunction = ctx.accessFunctionOverride;
    } else {
      const accessFn = ctx.accessFunctionList[ctx.accessAddress & 0xffff];
      if (accessFn === ramAccess) {
        ctx.accessMode = ACCESS_MODE_RAM;
      } else if (accessFn === romAccess) {
        ctx.accessMode = ACCESS_MODE_ROM;
      } else {
        ctx.accessFunction = accessFn;
      }
    }

    if (OPCODE_IS_BRANCH[opcode]) {
      if (isBranchTaken(cpu.ps, opcode)) {
        const target = ctx.nextPc + signed8(ctx.ram[ctx.accessAddress]);
        ctx.branchTaken = true;
        cycles++;
        // A taken branch does not poll the interrupts during its extra
        // cycle, so the next instruction still runs.
        if ((target ^ ctx.nextPc) & 0xff00) cycles++;
        else ctx.interruptPollCycle = 2;
      }
    } else if (ctx.pageCrossed && OPCODE_PAGE_CROSS_CYCLE[opcode]) {
      cycles++;
    }
    return cycles;
  }

  // Starts the next instruction or interrupt sequence and reserves its
  // cycles. Returns false when a hook took its place.
  function begin(ctx) {
    const cpu = ctx.cpu;
    const vector = ctx.nextInterruptVector;
    if (vector) {
      ctx.nextInterruptVector = 0;
      beginInterrupt(ctx, vector, 0, cpu.pc);
      return true;
    }

    const hook = ctx.pcHooks[cpu.pc];
    if (hook && hook(ctx)) return false;

    const opcode = ctx.ram[cpu.pc & 0xffff] & 0xff;
    if (onIllegalOpcode(ctx, opcode)) return false;

    ctx.currentInstructionCycle = ctx.cycleCounter;
    if (opcode === OPCODE_BRK) {
      // BRK is not maskable by I; it vectors like an IRQ with B=1 and pushes
      // PC+2.
      ctx.currentInstructionPc = cpu.pc & 0xffff;
      ctx.currentOpcode = opcode;
      beginInterrupt(ctx, IRQ_VECTOR, 1, cpu.pc + 2);
    } else {
      ctx.cycleCounter += decodeInstruction(ctx);
    }
    return true;
  }

  // The registers have not changed since the instruction began.
  function traceInstruction(ctx) {
    const cpu = ctx.cpu;
    ctx.instructionTraceHook(
      {
        pc: ctx.currentInstructionPc,
        a: cpu.a & 0xff,
        x: cpu.x & 0xff,
        y: cpu.y & 0xff,
        sp: cpu.sp & 0xff,
        p: getPs(ctx) & 0xff,
        cycles: ctx.currentInstructionCycle >>> 0,
      },
      ctx,
    );
  }

  function complete(ctx) {
    const isInterrupt = ctx.pending === PENDING_INTERRUPT;
    ctx.pending = PENDING_NONE;

    if (isInterrupt && !ctx.interruptBreakFlag) {
      completeInterrupt(ctx);
      return;
    }

    if (typeof ctx.instructionTraceHook === "function") traceInstruction(ctx);
    if (isInterrupt) {
      completeInterrupt(ctx);
    } else {
      ctx.cpu.pc = ctx.nextPc;
      OPCODE_EXEC_FUNCS[ctx.currentOpcode](ctx);
    }
    ctx.instructionCounter = (ctx.instructionCounter + 1) >>> 0;
  }

  function busCycle(ctx, cycle) {
    // A KIL opcode jams the CPU: no fetches and no interrupts until reset.
    if (ctx.halted) {
      if (ctx.cycleCounter <= cycle) ctx.cycleCounter = cycle + 1;
      return;
    }

    if (ctx.pending === PENDING_NONE) {
      if (ctx.cycleCounter > cycle) return;
      // The debugger stopped the CPU in the middle of a line.
      if (ctx.breakRun || ctx.instructionCounter === ctx.stopAtInstruction) return;
      ctx.cycleCounter = cycle;
    }

    if (cycle >= ctx.haltStartCycle && cycle < ctx.haltEndCycle) {
      ctx.cycleCounter++;
      return;
    }

    if (ctx.pending === PENDING_NONE && !begin(ctx)) return;

    const cyclesLeft = ctx.cycleCounter - cycle;
    if (ctx.pending === PENDING_INTERRUPT) {
      // The entry sequence does not poll for interrupts, so the first handler
      // instruction always runs. An NMI that was detected before the vector
      // is chosen takes the sequence over, one that arrives in that same
      // cycle is lost (AHRM 3.4, 4.8).
      if (cyclesLeft === 3) {
        if (ctx.nmiDetected) ctx.interruptVector = NMI_VECTOR;
        ctx.nmiPending = 0;
      }
    } else if (cyclesLeft === ctx.interruptPollCycle) {
      // Polled before the instruction changes P, so CLI, SEI and PLP take
      // effect one instruction later. RTI has already pulled P by then
      // (AHRM 3.4).
      const ps =
        ctx.currentOpcode === OPCODE_RTI
          ? ctx.ram[0x100 + ((ctx.cpu.sp + 1) & 0xff)]
          : ctx.cpu.ps;
      pollInterrupts(ctx, hasFlag(ps, FLAG_I));
    }

    if (cyclesLeft === 1) complete(ctx);
  }

  // Reads an address the way the CPU does, for the other bus masters.
  function read(ctx, address) {
    const accessAddress = ctx.accessAddress;
    ctx.accessAddress = address;
    const value = ctx.accessFunctionList[address](ctx, null) & 0xff;
    ctx.accessAddress = accessAddress;
    return value;
  }

  // The byte on the CPU's bus in a cycle that has not been clocked yet: the
  // instruction's own bytes, then the byte it accesses. Stack and dummy
  // accesses are not told apart.
  function busByte(ctx, cycle) {
    const pc = ctx.cpu.pc;
    const cyclesLeft = ctx.cycleCounter - cycle;
    if (ctx.pending !== PENDING_INSTRUCTION) return ctx.ram[pc];
    if (ctx.nextPc === ((pc + 1) & 0xffff)) return ctx.ram[ctx.nextPc];
    if (cyclesLeft === 1) return read(ctx, ctx.accessAddress & 0xffff);
    return ctx.ram[(cyclesLeft === 2 ? ctx.nextPc - 1 : pc + 1) & 0xffff];
  }

  // One machine cycle; dma tells that ANTIC has the bus. The interrupt inputs
  // are watched in every cycle, so an NMI that arrives while DMA or WSYNC
  // stretches the last cycle of an instruction is taken right after it
  // (AHRM 4.9).
  function clock(ctx, cycle, dma) {
    if (!dma) busCycle(ctx, cycle);
    ctx.nmiDetected = ctx.nmiPending;
    ctx.irqDetected = ctx.irqPending;
  }

  // Runs one instruction or interrupt sequence at once, without the beam
  // clock. The machine only does this to catch up after the debugger stopped
  // it in the middle of a line.
  function executeOne(ctx) {
    if (ctx.halted) {
      ctx.cycleCounter++;
      return;
    }

    if (ctx.pending === PENDING_NONE) {
      if (
        ctx.cycleCounter >= ctx.haltStartCycle &&
        ctx.cycleCounter < ctx.haltEndCycle
      ) {
        ctx.cycleCounter = ctx.haltEndCycle;
        return;
      }
      if (!ctx.nextInterruptVector) {
        ctx.nmiDetected = ctx.nmiPending;
        ctx.irqDetected = ctx.irqPending;
        pollInterrupts(ctx, hasFlag(ctx.cpu.ps, FLAG_I));
      }
      if (!begin(ctx)) return;
    }
    complete(ctx);
  }

  function run(ctx, cycleTarget) {
    while (
      ctx.cycleCounter < cycleTarget &&
      !ctx.breakRun &&
      ctx.instructionCounter !== ctx.stopAtInstruction
    ) {
      // The event function draws whole scan lines and clocks the CPU with
      // them; instructions run here only when no event is due.
      if (
        ctx.ioCycleTimedEventFunction &&
        ctx.cycleCounter >= ctx.ioCycleTimedEventCycle
      ) {
        ctx.ioCycleTimedEventFunction(ctx);
      } else {
        executeOne(ctx);
      }
    }
    ctx.breakRun = false;
    return ctx.cycleCounter;
  }

  // The part of an unfinished instruction that a snapshot has to keep. The
  // decoded operands are rebuilt from the registers and memory.
  function exportExecutionState(ctx) {
    return {
      pending: ctx.pending,
      nextPc: ctx.nextPc,
      nextInterruptVector: ctx.nextInterruptVector,
      interruptVector: ctx.interruptVector,
      interruptBreakFlag: ctx.interruptBreakFlag,
      nmiDetected: ctx.nmiDetected,
      irqDetected: ctx.irqDetected,
      haltStartCycle: ctx.haltStartCycle,
      haltEndCycle: ctx.haltEndCycle,
    };
  }

  // Call this after the registers, memory and banking are restored.
  function importExecutionState(ctx, state) {
    const source = state || {};
    ctx.pending = source.pending | 0;
    ctx.nextPc = source.nextPc & 0xffff;
    ctx.nextInterruptVector = source.nextInterruptVector & 0xffff;
    ctx.interruptVector = source.interruptVector & 0xffff;
    ctx.interruptBreakFlag = source.interruptBreakFlag | 0;
    ctx.nmiDetected = source.nmiDetected | 0;
    ctx.irqDetected = source.irqDetected | 0;
    ctx.haltStartCycle = +source.haltStartCycle || 0;
    ctx.haltEndCycle = +source.haltEndCycle || 0;
    if (ctx.pending === PENDING_INSTRUCTION) decodeInstruction(ctx);
  }

  function setPcHook(ctx, addr, fn) {
    ctx.pcHooks[addr & 0xffff] = fn;
  }

  function clearPcHook(ctx, addr) {
    delete ctx.pcHooks[addr & 0xffff];
  }

  function setMemoryWriteHook(ctx, fn) {
    ctx.memoryWriteHook = typeof fn === "function" ? fn : null;
  }

  window.A8E6502 = {
    makeContext: makeContext,
    setRom: setRom,
    setRam: setRam,
    setIo: setIo,
    nmi: nmi,
    reset: reset,
    run: run,
    clock: clock,
    busByte: busByte,
    read: read,
    executeOne: executeOne,
    exportExecutionState: exportExecutionState,
    importExecutionState: importExecutionState,
    setPcHook: setPcHook,
    clearPcHook: clearPcHook,
    setMemoryWriteHook: setMemoryWriteHook,
    // exposed for debugging/tests
    getPs: getPs,
    setPs: setPs,
    BCD_TO_BIN: BCD_TO_BIN,
    BIN_TO_BCD: BIN_TO_BCD,
  };
})();
