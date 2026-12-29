(function () {
  "use strict";

  function createApi(cfg) {
    const ATARI_CPU_HZ = cfg.ATARI_CPU_HZ;
    const CYCLES_PER_LINE = cfg.CYCLES_PER_LINE;

    const IO_AUDF1_POT0 = cfg.IO_AUDF1_POT0;
    const IO_AUDC1_POT1 = cfg.IO_AUDC1_POT1;
    const IO_AUDCTL_ALLPOT = cfg.IO_AUDCTL_ALLPOT;
    const IO_STIMER_KBCODE = cfg.IO_STIMER_KBCODE;
    const IO_IRQEN_IRQST = cfg.IO_IRQEN_IRQST;
    const IO_SKCTL_SKSTAT = cfg.IO_SKCTL_SKSTAT;
    const IO_CONSOL = cfg.IO_CONSOL;

    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const currentCycle = cfg.currentCycle;
    const cycleTimedEventUpdate = cfg.cycleTimedEventUpdate;
    const raisePokeyIrq = cfg.raisePokeyIrq;
    const pokeySioApi =
      window.A8EPokeySio && window.A8EPokeySio.createApi
        ? window.A8EPokeySio.createApi(
            Object.assign({}, cfg, {
              setReceiving: setReceiving,
              serialTimerPeriod: serialTimerPeriod,
            }),
          )
        : null;
    if (!pokeySioApi) throw new Error("A8EPokeySio is not loaded");

    // --- Clocks, timers and noise generators; match Pokey.c ---

    // Cycles from the clock pulse that makes a timer underflow until IRQST
    // shows it. The counter is reloaded one cycle earlier (AHRM 5.2, 5.3).
    const TIMER_FIRE_DELAY = 5;
    // A linked high timer underflows three cycles after its low timer.
    const TIMER_LINK_DELAY = 3;
    // STIMER reloads the counters three cycles after the write.
    const STIMER_RELOAD_DELAY = 3;

    // The polynomial counters shift once per cycle, so their outputs only
    // depend on the time since initialization mode ended (AHRM 5.5). RANDOM
    // shows eight bits of the 9- or 17-bit counter; the audio circuits see its
    // inverted bit 0.
    const RANDOM9 = new Uint8Array(511);
    const RANDOM17 = new Uint8Array(131071);
    for (let i = 0, l9 = 0x1ff, l17 = 0x1ffff; i < RANDOM17.length; i++) {
      if (i < RANDOM9.length) {
        RANDOM9[i] = l9 >> 1;
        l9 = (l9 >> 1) | (((l9 ^ (l9 >> 5)) & 1) << 8);
      }
      RANDOM17[i] = l17;
      l17 =
        ((l17 >> 1) & 0xff7f) |
        ((((l17 >> 8) ^ (l17 >> 13)) & 1) << 7) |
        ((l17 & 1) << 16);
    }
    const POLY4 = [0, 0, 0, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1, 0, 1];
    // The 5-bit pattern of AHRM 5.5 inverted: the audio circuits see a
    // constant 1 in initialization mode.
    const POLY5 = [
      1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1, 1, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0,
      1, 0, 1, 1, 0, 0,
    ];

    // Shifts of the polynomial counters up to a cycle. The first one shows two
    // cycles after the write that ends initialization mode: STA SKCTL + LDA
    // RANDOM reads $1F (AHRM 5.5).
    function polyShifts(pokey, cycle) {
      return Math.max(0, cycle - pokey.clockStart - 1);
    }

    function randomAt(ctx, shifts) {
      return ctx.sram[IO_AUDCTL_ALLPOT] & 0x80
        ? RANDOM9[shifts % RANDOM9.length]
        : RANDOM17[shifts % RANDOM17.length];
    }

    function readRandom(ctx) {
      return randomAt(ctx, polyShifts(ctx.ioData.pokey, currentCycle(ctx)));
    }

    // AUDCTL bits 4 and 3 link channels 1+2 and 3+4 (index 1 and 3 is high).
    function isLinkedHigh(ctx, channel) {
      const audctl = ctx.sram[IO_AUDCTL_ALLPOT];
      return (
        (channel === 1 && (audctl & 0x10) !== 0) ||
        (channel === 3 && (audctl & 0x08) !== 0)
      );
    }

    // Cycles between two pulses of a channel's clock: AUDCTL bits 6 and 5 give
    // channels 1 and 3 the machine clock, bit 0 selects 15 or 64 kHz (AHRM 5.4).
    function clockPeriod(ctx, channel) {
      const audctl = ctx.sram[IO_AUDCTL_ALLPOT];
      if (channel === 0 && audctl & 0x40) return 1;
      if (channel === 2 && audctl & 0x20) return 1;
      return audctl & 0x01 ? CYCLES_PER_LINE : 28;
    }

    // First pulse of a clock at or after a cycle. The 64 and 15 kHz clocks are
    // free-running: only initialization mode stops and resets them, and they
    // pulse 19 and 78 cycles after it ends (AHRM 5.2).
    function nextClockPulse(pokey, period, cycle) {
      if (period === 1) return cycle;
      if (pokey.clockStart === CYCLE_NEVER) return CYCLE_NEVER;
      const first = pokey.clockStart + (period === 28 ? 19 : 78);
      if (cycle <= first) return first;
      return first + Math.ceil((cycle - first) / period) * period;
    }

    // Asynchronous receive mode (SKCTL bit 4) holds timers 3 and 4 in reset
    // until a start bit arrives (AHRM 5.6).
    function isHeldInReset(ctx, channel) {
      return (
        channel >= 2 &&
        (ctx.sram[IO_SKCTL_SKSTAT] & 0x10) !== 0 &&
        !ctx.ioData.pokey.receiving
      );
    }

    // Let a counter run on from a cycle with its `count` pulses to go. A linked
    // high timer has no clock of its own: its low timer counts it down.
    function startTimer(ctx, index, cycle) {
      const channel = ctx.ioData.pokey.channels[index];
      if (isLinkedHigh(ctx, index) || isHeldInReset(ctx, index)) {
        channel.fire = CYCLE_NEVER;
        return;
      }
      const period = clockPeriod(ctx, index);
      channel.fire =
        nextClockPulse(ctx.ioData.pokey, period, cycle) +
        (channel.count - 1) * period +
        TIMER_FIRE_DELAY;
    }

    // AUDF = N counts N + 1 pulses; it is read only here (AHRM 5.3).
    function reloadTimer(ctx, index, cycle) {
      ctx.ioData.pokey.channels[index].count =
        ctx.sram[IO_AUDF1_POT0 + 2 * index] + 1;
      startTimer(ctx, index, cycle);
    }

    // STIMER and the two-tone resync reload a counter without firing it, but
    // come too late for an underflow that shows by the reload cycle (AHRM 5.3,
    // 5.6).
    function forceReload(ctx, index, cycle) {
      const channel = ctx.ioData.pokey.channels[index];
      channel.reload = cycle;
      if (channel.fire > cycle) reloadTimer(ctx, index, cycle);
    }

    // AUDCTL and SKCTL switch the clocks under the running counters. Take the
    // pulses still to go before the change...
    function stopTimers(ctx, cycle) {
      const pokey = ctx.ioData.pokey;
      for (let i = 0; i < 4; i++) {
        const channel = pokey.channels[i];
        if (channel.fire === CYCLE_NEVER || channel.count === 0) continue;
        const period = clockPeriod(ctx, i);
        const lastPulse = channel.fire - TIMER_FIRE_DELAY;
        channel.count =
          lastPulse > cycle
            ? (lastPulse - nextClockPulse(pokey, period, cycle + 1)) / period + 1
            : 0;
      }
    }

    // ...and count them with the new clock after it.
    function restartTimers(ctx, cycle) {
      for (let i = 0; i < 4; i++) {
        if (ctx.ioData.pokey.channels[i].count !== 0) {
          startTimer(ctx, i, cycle + 1);
        }
      }
    }

    // Start over from the registers, for snapshots without POKEY's own state.
    function restartAllTimers(ctx, cycle) {
      const pokey = ctx.ioData.pokey;
      const init = (ctx.sram[IO_SKCTL_SKSTAT] & 0x03) === 0;
      pokey.lastCycle = cycle;
      pokey.clockStart = init ? CYCLE_NEVER : cycle;
      for (let i = 0; i < 4; i++) {
        reloadTimer(ctx, i, cycle);
      }
      updateTimerEvent(ctx);
    }

    // A timer pulse clocks the noise/tone flip-flop (AHRM 5.3, Table 8). It
    // does so in volume-only mode as well, where the output just is not used.
    // The noise reaches channels 1 to 4 one clock apart (AHRM 5.5).
    function clockOutput(ctx, index, cycle) {
      const pokey = ctx.ioData.pokey;
      const channel = pokey.channels[index];
      const audc = ctx.sram[IO_AUDC1_POT1 + 2 * index];
      const audctl = ctx.sram[IO_AUDCTL_ALLPOT];
      const shifts = Math.max(0, polyShifts(pokey, cycle) - index);

      if (audc & 0x80 || POLY5[shifts % 31]) {
        if (audc & 0x20) channel.output ^= 1;
        else if (audc & 0x40) channel.output = POLY4[shifts % 15];
        else channel.output = ~randomAt(ctx, shifts) & 1;
      }

      // Channels 3 and 4 clock the high-pass flip-flops of 1 and 2.
      if (index === 2 && audctl & 0x04) pokey.highPass[0] = pokey.channels[0].output;
      if (index === 3 && audctl & 0x02) pokey.highPass[1] = pokey.channels[1].output;
    }

    const TIMER_IRQS = [cfg.IRQ_TIMER_1, cfg.IRQ_TIMER_2, 0, cfg.IRQ_TIMER_4];

    function fireTimer(ctx, index, cycle) {
      const channels = ctx.ioData.pokey.channels;
      const channel = channels[index];
      const skctl = ctx.sram[IO_SKCTL_SKSTAT];
      const forced = channel.reload >= cycle;
      const reload = forced ? channel.reload : cycle - 1;

      if (!forced && index < 3 && isLinkedHigh(ctx, index + 1)) {
        // A linked low timer is not reloaded; it wraps around and counts the
        // high timer down, which then reloads both (AHRM 5.3).
        const high = channels[index + 1];
        channel.count = 256;
        startTimer(ctx, index, cycle - TIMER_FIRE_DELAY + 1);
        if (high.count !== 0 && --high.count === 0) {
          high.fire = cycle + TIMER_LINK_DELAY;
        }
      } else {
        reloadTimer(ctx, index, reload);
      }

      if (isLinkedHigh(ctx, index)) reloadTimer(ctx, index - 1, reload);

      clockOutput(ctx, index, cycle);
      if (TIMER_IRQS[index]) raisePokeyIrq(ctx, TIMER_IRQS[index]);

      // Two-tone mode (SKCTL bit 3) resyncs timers 1 and 2 two cycles after a
      // reload of timer 2, or of timer 1 while the serial output sends a 1. The
      // data bits of a cassette transfer are not modeled; the output idles at 1
      // unless the force break bit is set (AHRM 5.6).
      if (skctl & 0x08 && (index === 1 || (index === 0 && !(skctl & 0x80)))) {
        forceReload(ctx, 0, cycle + 1);
        forceReload(ctx, 1, cycle + 1);
      }
    }

    // Schedule the next timer underflow that can raise an enabled IRQ. Linking
    // and two-tone mode tie the two timers of a pair together, so watch both.
    function updateTimerEvent(ctx) {
      const io = ctx.ioData;
      const channels = io.pokey.channels;
      const irqen = ctx.sram[IO_IRQEN_IRQST];
      let next = CYCLE_NEVER;
      if (irqen & (cfg.IRQ_TIMER_1 | cfg.IRQ_TIMER_2)) {
        next = Math.min(channels[0].fire, channels[1].fire);
      }
      if (irqen & cfg.IRQ_TIMER_4) {
        next = Math.min(next, channels[2].fire, channels[3].fire);
      }
      io.pokeyTimerCycle = next;
      cycleTimedEventUpdate(ctx);
    }

    // The period of timer 2 or 4, the serial output clocks, or 0 while its
    // clock is stopped (AHRM 5.3).
    function serialTimerPeriod(ctx, index) {
      const sram = ctx.sram;
      let divisor = sram[IO_AUDF1_POT0 + 2 * index] + 1;
      let period = clockPeriod(ctx, index);
      if (isLinkedHigh(ctx, index)) {
        divisor = (divisor - 1) * 256 + sram[IO_AUDF1_POT0 + 2 * (index - 1)] + 1;
        period = clockPeriod(ctx, index - 1);
        if (period === 1) return divisor + 6;
      }
      return ctx.ioData.pokey.clockStart === CYCLE_NEVER ? 0 : divisor * period;
    }

    // --- Audio output ---

    // Channel DAC output in 0.01 V steps: the volume bits weigh 0.12, 0.26,
    // 0.56 and 1.12 V (AHRM E.2).
    const CHANNEL_LEVEL = [
      0, 12, 26, 38, 56, 68, 82, 94, 112, 124, 138, 150, 168, 180, 194, 206,
    ];
    const MIX_LEVEL_MAX = 206 * 4;
    // The summed DAC output saturates (AHRM E.2): linear up to 14% of the
    // four-channel maximum, then exponential. Maps the level sum to 0..1.
    const MIX_OUTPUT = new Float64Array(MIX_LEVEL_MAX + 1);
    for (let i = 0; i <= MIX_LEVEL_MAX; i++) {
      const x = i / MIX_LEVEL_MAX;
      MIX_OUTPUT[i] =
        x <= 0.14
          ? 2.171 * x
          : 2.171 * (0.14 + (1 - Math.exp(-2.85 * (x - 0.14))) / 2.85);
    }

    // CONSOL bit 3 against the POKEY output, about one channel at volume 8. The
    // AHRM gives no figure (E.4).
    const SPEAKER_LEVEL = 0.3;
    const POKEY_MIX_GAIN = 0.75;

    function mixLevel(ctx) {
      const pokey = ctx.ioData.pokey;
      let sum = 0;
      for (let i = 0; i < 4; i++) {
        const audc = ctx.sram[IO_AUDC1_POT1 + 2 * i];
        let output = pokey.channels[i].output;
        // The high-pass flip-flop is 1 while its filter is off, which inverts
        // channels 1 and 2 (AHRM 5.3).
        if (i < 2) output ^= pokey.highPass[i];
        if (output || audc & 0x10) sum += CHANNEL_LEVEL[audc & 0x0f];
      }
      return MIX_OUTPUT[sum];
    }

    function emitSample(st, level, speaker) {
      // The first amplifier stage couples POKEY with a time constant of 2.6 ms,
      // the second one POKEY and the speaker line with 24.7 ms, and that one
      // clips its input (AHRM E.3-E.5).
      st.stage1Level += (level - st.stage1Level) * st.stage1Rate;
      let signal = level - st.stage1Level + speaker;
      st.stage2Level += (signal - st.stage2Level) * st.stage2Rate;
      signal = Math.max(-0.5, Math.min(0.65, signal - st.stage2Level));

      st.samples[st.sampleCount++] = signal * POKEY_MIX_GAIN;
      if (st.sampleCount === st.samples.length) flushSamples(st);
    }

    function flushSamples(st) {
      pokeyAudioRingWrite(st, st.samples, st.sampleCount);
      st.sampleCount = 0;
      pokeyAudioAdjustRate(st);
    }

    // Steer the ring towards its target level with slightly longer or shorter
    // samples.
    function pokeyAudioAdjustRate(st) {
      const base = st.cyclesPerSampleBase;
      const target = st.targetBufferSamples;
      const fill = st.ringCount + Math.max(0, st.externalFillLevelSamples);
      const deadband = Math.max(64, target / POKEY_AUDIO_FILL_DEADBAND_DIVISOR);
      let delta = fill - target;
      if (Math.abs(delta) < deadband) delta = 0;
      delta = Math.max(-1, Math.min(1, delta / target));
      const wanted = base * (1 + delta / POKEY_AUDIO_MAX_ADJUST_DIVISOR);
      const slew = base / POKEY_AUDIO_CPS_SLEW_DIVISOR;
      st.cyclesPerSample = Math.max(
        st.cyclesPerSample - slew,
        Math.min(st.cyclesPerSample + slew, wanted),
      );
    }

    // Everything that shapes the output is constant up to the cycle.
    function render(ctx, cycle) {
      const pokey = ctx.ioData.pokey;
      const st = ctx.ioData.pokeyAudio;
      let cycles = cycle - pokey.lastCycle;
      pokey.lastCycle = cycle;
      if (!st || cycles === 0) return;

      const level = mixLevel(ctx);
      const speaker = ctx.sram[IO_CONSOL] & 0x08 ? 0 : SPEAKER_LEVEL;
      while (st.sampleCycles + cycles >= st.cyclesPerSample) {
        const length = st.cyclesPerSample;
        const part = length - st.sampleCycles;
        emitSample(
          st,
          (st.samplePokey + level * part) / length,
          (st.sampleSpeaker + speaker * part) / length,
        );
        cycles -= part;
        st.sampleCycles = 0;
        st.samplePokey = 0;
        st.sampleSpeaker = 0;
      }
      st.sampleCycles += cycles;
      st.samplePokey += level * cycles;
      st.sampleSpeaker += speaker * cycles;
    }

    // Bring the timers and the audio output up to a cycle. Call it before a
    // register write changes what they do from there on.
    function pokeySync(ctx, cycle) {
      const pokey = ctx.ioData.pokey;
      if (cycle <= pokey.lastCycle) return;

      const channels = pokey.channels;
      for (;;) {
        let next = 0;
        for (let i = 1; i < 4; i++) {
          if (channels[i].fire < channels[next].fire) next = i;
        }
        const fire = channels[next].fire;
        if (fire > cycle) break;
        render(ctx, fire);
        fireTimer(ctx, next, fire);
      }
      render(ctx, cycle);
      updateTimerEvent(ctx);
    }

    function audctlWrite(ctx, value) {
      const pokey = ctx.ioData.pokey;
      const now = currentCycle(ctx);
      pokeySync(ctx, now);
      stopTimers(ctx, now);
      ctx.sram[IO_AUDCTL_ALLPOT] = value;
      // A disabled high-pass filter holds its flip-flop at 1.
      if (!(value & 0x04)) pokey.highPass[0] = 1;
      if (!(value & 0x02)) pokey.highPass[1] = 1;
      restartTimers(ctx, now);
      updateTimerEvent(ctx);
    }

    // All timers reload without firing and the output flip-flops go to 1. The
    // 15 and 64 kHz clocks keep their phase (AHRM 5.3).
    function stimerWrite(ctx) {
      const now = currentCycle(ctx);
      pokeySync(ctx, now);
      for (let i = 0; i < 4; i++) {
        ctx.ioData.pokey.channels[i].output = 1;
        forceReload(ctx, i, now + STIMER_RELOAD_DELAY);
      }
      updateTimerEvent(ctx);
    }

    function skctlWrite(ctx, value) {
      const pokey = ctx.ioData.pokey;
      const now = currentCycle(ctx);
      const wasHeld = isHeldInReset(ctx, 3);
      const init = (value & 0x03) === 0;

      pokeySync(ctx, now);
      pokeyPotUpdate(ctx);
      stopTimers(ctx, now);
      ctx.sram[IO_SKCTL_SKSTAT] = value;

      // Initialization mode holds the 15/64 kHz clocks, the polynomial counters
      // and the serial port in reset (AHRM 5.2).
      if (init) {
        pokeySioApi.serialReset(ctx);
        pokey.clockStart = CYCLE_NEVER;
      } else if (pokey.clockStart === CYCLE_NEVER) {
        pokey.clockStart = now;
      }

      restartTimers(ctx, now);
      if (wasHeld || isHeldInReset(ctx, 3)) {
        reloadTimer(ctx, 2, now);
        reloadTimer(ctx, 3, now);
      }
      updateTimerEvent(ctx);
      potAlignScan(ctx);
      scanKeyboard(ctx);
    }

    // The serial input shift register is busy from the start bit to the stop
    // bit (SKSTAT bit 1). In asynchronous receive mode timers 3 and 4 run just
    // that long, which gives the sound of a disk load (AHRM 5.6).
    function setReceiving(ctx, receiving) {
      const pokey = ctx.ioData.pokey;
      if (receiving) ctx.ram[IO_SKCTL_SKSTAT] &= ~0x02;
      else ctx.ram[IO_SKCTL_SKSTAT] |= 0x02;
      if (pokey.receiving === receiving) return;

      pokeySync(ctx, currentCycle(ctx));
      pokey.receiving = receiving;
      if (ctx.sram[IO_SKCTL_SKSTAT] & 0x10) {
        reloadTimer(ctx, 2, pokey.lastCycle);
        reloadTimer(ctx, 3, pokey.lastCycle);
        updateTimerEvent(ctx);
      }
    }

    // --- Keyboard ---

    // Scan the key matrix. A key registers only while it is the only one down,
    // and it stays the pressed key until it is released (AHRM 5.8, debounce
    // on). The scan runs at once instead of over many 15 kHz clocks. With SKCTL
    // bit 1 off it stops: no key counts as pressed and the Shift bit freezes.
    function scanKeyboard(ctx) {
      const io = ctx.ioData;
      const ram = ctx.ram;

      if (!(ctx.sram[IO_SKCTL_SKSTAT] & 0x02)) {
        io.pressedKey = -1;
        ram[IO_SKCTL_SKSTAT] |= 0x04;
        return;
      }

      if (io.shiftKeyDown) ram[IO_SKCTL_SKSTAT] &= ~0x08;
      else ram[IO_SKCTL_SKSTAT] |= 0x08;

      if (io.pressedKey >= 0 && io.keyMatrix[io.pressedKey]) return;

      io.pressedKey = -1;
      ram[IO_SKCTL_SKSTAT] |= 0x04;
      const key = io.keyMatrix.findIndex(Boolean);
      if (key < 0 || io.keyMatrix.some((state, i) => state && i !== key)) return;

      // A new key while the keyboard IRQ is still pending is an overrun.
      if (!(ram[IO_IRQEN_IRQST] & cfg.IRQ_OTHER_KEY_PRESSED)) {
        ram[IO_SKCTL_SKSTAT] &= ~0x40;
      }

      io.pressedKey = key;
      ram[IO_STIMER_KBCODE] = (io.keyMatrix[key] & 0xc0) | key;
      ram[IO_SKCTL_SKSTAT] &= ~0x04;
      raisePokeyIrq(ctx, cfg.IRQ_OTHER_KEY_PRESSED);
    }

    // Keys as they close and open contacts in the key matrix; bits 6 and 7 of
    // the key code are the Shift and Control state.
    function keyDown(ctx, keyCode) {
      ctx.ioData.keyMatrix[keyCode & 0x3f] = (keyCode & 0xc0) | 0x01;
      scanKeyboard(ctx);
    }

    function keyUp(ctx, keyCode) {
      ctx.ioData.keyMatrix[keyCode & 0x3f] = 0;
      scanKeyboard(ctx);
    }

    function shiftKey(ctx, down) {
      ctx.ioData.shiftKeyDown = down;
      scanKeyboard(ctx);
    }

    function breakKey(ctx) {
      if (ctx.sram[IO_SKCTL_SKSTAT] & 0x02) {
        raisePokeyIrq(ctx, cfg.IRQ_BREAK_KEY_PRESSED);
      }
    }

    function releaseAllKeys(ctx) {
      ctx.ioData.keyMatrix.fill(0);
      ctx.ioData.shiftKeyDown = false;
      scanKeyboard(ctx);
    }

    // --- Audio sample buffer ---
    const POKEY_AUDIO_RING_SIZE = 4096; // power-of-two
    const POKEY_AUDIO_TARGET_BUFFER_SAMPLES = 1024;
    const POKEY_AUDIO_MAX_ADJUST_DIVISOR = 200; // +/-0.5%
    const POKEY_AUDIO_FILL_DEADBAND_DIVISOR = 8; // +/-12.5% fill deadband
    const POKEY_AUDIO_CPS_SLEW_DIVISOR = 1000; // max change per adjustment (~0.1%)

    function pokeyAudioCreateState(sampleRate) {
      const st = {
        sampleRate: sampleRate || 48000,
        targetBufferSamples: POKEY_AUDIO_TARGET_BUFFER_SAMPLES,
        externalFillLevelSamples: -1,

        // The sample being built: its length in cycles, the cycles covered so
        // far and the levels summed over them.
        cyclesPerSample: 0,
        cyclesPerSampleBase: 0,
        sampleCycles: 0,
        samplePokey: 0,
        sampleSpeaker: 0,

        // AC coupling of the two amplifier stages (AHRM E.3, E.5).
        stage1Rate: 0,
        stage1Level: 0,
        stage2Rate: 0,
        stage2Level: 0,

        samples: new Float32Array(128), // finished ones on their way to the ring
        sampleCount: 0,
        ring: new Float32Array(POKEY_AUDIO_RING_SIZE),
        ringSize: POKEY_AUDIO_RING_SIZE,
        ringMask: POKEY_AUDIO_RING_SIZE - 1,
        ringRead: 0,
        ringWrite: 0,
        ringCount: 0,
        lastSample: 0.0,
      };
      st.stage1Rate = 1 - Math.exp(-1 / (0.0026 * st.sampleRate));
      st.stage2Rate = 1 - Math.exp(-1 / (0.0247 * st.sampleRate));
      pokeyAudioSetTurbo(st, false);
      return st;
    }

    function pokeyAudioSetTargetBufferSamples(st, n) {
      if (!st) return;
      const ringSize = st.ringSize | 0;
      let max = ((ringSize * 3) / 4) | 0;
      if (max < 1) max = ringSize > 0 ? (ringSize - 1) | 0 : 1;
      let target = n | 0;
      if (target < 256) target = 256;
      if (target > max) target = max;
      st.targetBufferSamples = target | 0;
    }

    function pokeyAudioSetFillLevelHint(st, n) {
      if (!st) return;
      let hint = n | 0;
      if (hint < 0) hint = -1;
      st.externalFillLevelSamples = hint;
    }

    // Turbo runs the machine four times as fast, so a sample covers four times
    // the cycles.
    function pokeyAudioSetTurbo(st, turbo) {
      if (!st) return;
      st.cyclesPerSampleBase = (ATARI_CPU_HZ * (turbo ? 4 : 1)) / st.sampleRate;
      st.cyclesPerSample = st.cyclesPerSampleBase;
    }

    function pokeyAudioRingWrite(st, samples, count) {
      if (!st || !samples || !count) return;
      const ring = st.ring;
      if (!ring || !ring.length) return;
      const ringSize = st.ringSize | 0;
      const ringMask = st.ringMask | 0;

      if (count >= ringSize) {
        ring.set(samples.subarray(count - ringSize, count), 0);
        st.ringRead = 0;
        st.ringWrite = 0;
        st.ringCount = ringSize;
        return;
      }

      const freeSpace = ringSize - (st.ringCount | 0);
      const drop = count > freeSpace ? count - freeSpace : 0;
      if (drop) {
        st.ringRead = (st.ringRead + drop) & ringMask;
        st.ringCount = (st.ringCount - drop) | 0;
      }

      let first = count;
      const toEnd = ringSize - (st.ringWrite | 0);
      if (first > toEnd) first = toEnd;
      ring.set(samples.subarray(0, first), st.ringWrite | 0);
      const second = count - first;
      if (second) ring.set(samples.subarray(first, first + second), 0);

      st.ringWrite = ((st.ringWrite + count) & ringMask) | 0;
      st.ringCount = (st.ringCount + count) | 0;
    }

    function pokeyAudioRingRead(st, out, count) {
      if (!st || !out || !count) return 0;
      const ring = st.ring;
      if (!ring || !ring.length) return 0;

      const ringSize = st.ringSize | 0;
      const ringMask = st.ringMask | 0;
      const avail = st.ringCount | 0;
      const toRead = count < avail ? count : avail;

      let first = toRead;
      const toEnd = ringSize - (st.ringRead | 0);
      if (first > toEnd) first = toEnd;
      out.set(ring.subarray(st.ringRead | 0, (st.ringRead + first) | 0), 0);
      const second = toRead - first;
      if (second) out.set(ring.subarray(0, second), first);

      st.ringRead = ((st.ringRead + toRead) & ringMask) | 0;
      st.ringCount = (st.ringCount - toRead) | 0;
      return toRead | 0;
    }

    function pokeyAudioDrain(st, maxSamples) {
      if (!st) return null;
      flushSamples(st);
      let n = st.ringCount | 0;
      if (n <= 0) return null;
      if (maxSamples && n > maxSamples) n = maxSamples | 0;
      let out = new Float32Array(n);
      const got = pokeyAudioRingRead(st, out, n);
      if (got !== n) out = out.subarray(0, got);
      return out;
    }

    function pokeyAudioClear(st) {
      if (!st) return;
      st.sampleCount = 0;
      st.ringRead = 0;
      st.ringWrite = 0;
      st.ringCount = 0;
      st.lastSample = 0.0;
    }

    function pokeyAudioResetState(st) {
      if (!st) return;
      st.sampleCycles = 0;
      st.samplePokey = 0;
      st.sampleSpeaker = 0;
      st.stage1Level = 0;
      st.stage2Level = 0;
      pokeyAudioClear(st);
    }

    function pokeyAudioConsume(st, out) {
      if (!st || !out) return;
      flushSamples(st);
      const got = pokeyAudioRingRead(st, out, out.length | 0);
      if (got > 0) st.lastSample = out[got - 1] || 0.0;
      out.fill(st.lastSample, got);
    }

    // --- POKEY pot scan (POT0..POT7 / ALLPOT) ---
    const POKEY_POT_SLOW_MAX = 228;
    const POKEY_POT_FAST_MAX = 229;
    const POKEY_POT_SLOW_CYCLES_PER_COUNT = CYCLES_PER_LINE;

    function pokeyPotFastScanEnabled(ctx) {
      return (ctx.sram[IO_SKCTL_SKSTAT] & 0x04) !== 0;
    }

    function pokeyPotStepCycles(ctx) {
      if (pokeyPotFastScanEnabled(ctx)) return 1;
      return (ctx.sram[IO_SKCTL_SKSTAT] & 0x03) !== 0
        ? POKEY_POT_SLOW_CYCLES_PER_COUNT
        : 0;
    }

    function pokeyPotTerminalCount(ctx) {
      return pokeyPotFastScanEnabled(ctx) ? POKEY_POT_FAST_MAX : POKEY_POT_SLOW_MAX;
    }

    function pokeyPotRefreshReadRegisters(ctx) {
      const io = ctx.ioData;
      if (!io || !io.pokeyPotScanActive) return;

      const count = io.pokeyPotCounter & 0xff;
      const terminal =
        io.pokeyPotScanTerminalCycle !== CYCLE_NEVER
          ? count
          : pokeyPotTerminalCount(ctx);
      let allpot = 0xff;

      for (let p = 0; p < 8; p++) {
        const rawTarget = io.pokeyPotValues[p] & 0xff;
        const target = rawTarget > terminal ? terminal : rawTarget;
        const saturates = rawTarget >= terminal;

        if (!io.pokeyPotLatched[p] && !saturates && count >= target) {
          io.pokeyPotLatched[p] = 1;
        }

        if (io.pokeyPotLatched[p]) {
          ctx.ram[(IO_AUDF1_POT0 + p) & 0xffff] = target & 0xff;
          allpot &= ~(1 << p);
        } else {
          ctx.ram[(IO_AUDF1_POT0 + p) & 0xffff] = count & 0xff;
        }
      }

      ctx.ram[IO_AUDCTL_ALLPOT] = allpot & 0xff;
    }

    function pokeyPotFinishScan(ctx) {
      const io = ctx.ioData;
      if (!io) return;

      const finalValue = io.pokeyPotCounter & 0xff;
      for (let p = 0; p < 8; p++) {
        if (!io.pokeyPotLatched[p]) {
          ctx.ram[(IO_AUDF1_POT0 + p) & 0xffff] = finalValue;
        }
      }

      io.pokeyPotScanActive = false;
      io.pokeyPotScanTerminalCycle = CYCLE_NEVER;
      ctx.ram[IO_AUDCTL_ALLPOT] = 0x00;
    }

    // The slow scan counts on the 15 kHz clock, 81 + 114n cycles after
    // initialization mode ended; the fast scan counts every cycle (AHRM 5.9).
    // Set the cycle to count from when a scan starts or SKCTL changes.
    function potAlignScan(ctx) {
      const io = ctx.ioData;
      const now = currentCycle(ctx);
      const slow = io.pokey.clockStart !== CYCLE_NEVER && !pokeyPotFastScanEnabled(ctx);
      io.pokeyPotScanLastCycle = slow
        ? nextClockPulse(io.pokey, CYCLES_PER_LINE, now - 2) + 3 - CYCLES_PER_LINE
        : now;
    }

    function pokeyPotStartScan(ctx) {
      const io = ctx.ioData;
      if (!io) return;
      io.pokeyPotScanActive = true;
      potAlignScan(ctx);
      io.pokeyPotScanTerminalCycle = CYCLE_NEVER;
      io.pokeyPotCounter = 0;
      io.pokeyPotLatched.fill(0);

      for (let i = 0; i < 8; i++) ctx.ram[(IO_AUDF1_POT0 + i) & 0xffff] = 0x00;
      ctx.ram[IO_AUDCTL_ALLPOT] = 0xff;
    }

    function pokeyPotUpdate(ctx) {
      const io = ctx.ioData;
      if (!io || !io.pokeyPotScanActive) return;

      const now = currentCycle(ctx);

      if (io.pokeyPotScanTerminalCycle === CYCLE_NEVER) {
        const stepCycles = pokeyPotStepCycles(ctx);
        if (stepCycles > 0) {
          const terminal = pokeyPotTerminalCount(ctx);
          const elapsed = now - io.pokeyPotScanLastCycle;
          const steps = Math.floor(elapsed / stepCycles);
          const stepsToTerminal = terminal - (io.pokeyPotCounter & 0xff);
          if (steps > 0) {
            if (steps >= stepsToTerminal) {
              io.pokeyPotCounter = terminal & 0xff;
              io.pokeyPotScanLastCycle += stepsToTerminal * stepCycles;
              io.pokeyPotScanTerminalCycle = io.pokeyPotScanLastCycle;
            } else {
              io.pokeyPotCounter = ((io.pokeyPotCounter & 0xff) + steps) & 0xff;
              io.pokeyPotScanLastCycle += steps * stepCycles;
            }
          }
        }
      }

      pokeyPotRefreshReadRegisters(ctx);

      if (
        io.pokeyPotScanTerminalCycle !== CYCLE_NEVER &&
        now > io.pokeyPotScanTerminalCycle
      ) {
        pokeyPotFinishScan(ctx);
      }
    }

    return {
      createState: pokeyAudioCreateState,
      setTargetBufferSamples: pokeyAudioSetTargetBufferSamples,
      setFillLevelHint: pokeyAudioSetFillLevelHint,
      setTurbo: pokeyAudioSetTurbo,
      drain: pokeyAudioDrain,
      clear: pokeyAudioClear,
      resetState: pokeyAudioResetState,
      sync: pokeySync,
      consume: pokeyAudioConsume,
      restartTimers: restartAllTimers,
      updateTimerEvent: updateTimerEvent,
      readRandom: readRandom,
      audctlWrite: audctlWrite,
      stimerWrite: stimerWrite,
      skctlWrite: skctlWrite,
      potStartScan: pokeyPotStartScan,
      potUpdate: pokeyPotUpdate,
      keyDown: keyDown,
      keyUp: keyUp,
      shiftKey: shiftKey,
      breakKey: breakKey,
      releaseAllKeys: releaseAllKeys,
      seroutWrite: pokeySioApi.seroutWrite,
      serinRead: pokeySioApi.serinRead,
      serialInputSync: pokeySioApi.serialInputSync,
      sioCommandLine: pokeySioApi.commandLine,
    };
  }

  window.A8EPokeyAudio = {
    createApi: createApi,
  };
})();

