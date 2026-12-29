(function () {
  "use strict";

  function createApi(cfg) {
    const ATARI_CPU_HZ = cfg.ATARI_CPU_HZ;
    const CYCLES_PER_LINE = cfg.CYCLES_PER_LINE;
    const POKEY_AUDIO_MAX_CATCHUP_CYCLES = cfg.POKEY_AUDIO_MAX_CATCHUP_CYCLES;

    const IO_AUDF1_POT0 = cfg.IO_AUDF1_POT0;
    const IO_AUDC1_POT1 = cfg.IO_AUDC1_POT1;
    const IO_AUDF2_POT2 = cfg.IO_AUDF2_POT2;
    const IO_AUDC2_POT3 = cfg.IO_AUDC2_POT3;
    const IO_AUDF3_POT4 = cfg.IO_AUDF3_POT4;
    const IO_AUDC3_POT5 = cfg.IO_AUDC3_POT5;
    const IO_AUDF4_POT6 = cfg.IO_AUDF4_POT6;
    const IO_AUDC4_POT7 = cfg.IO_AUDC4_POT7;
    const IO_AUDCTL_ALLPOT = cfg.IO_AUDCTL_ALLPOT;
    const IO_STIMER_KBCODE = cfg.IO_STIMER_KBCODE;
    const IO_SKCTL_SKSTAT = cfg.IO_SKCTL_SKSTAT;

    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const cycleTimedEventUpdate = cfg.cycleTimedEventUpdate;
    const pokeySioApi =
      window.A8EPokeySio && window.A8EPokeySio.createApi
        ? window.A8EPokeySio.createApi({
            IO_SEROUT_SERIN: cfg.IO_SEROUT_SERIN,
            IO_IRQEN_IRQST: cfg.IO_IRQEN_IRQST,
            IO_SKCTL_SKSTAT: cfg.IO_SKCTL_SKSTAT,
            CYCLE_NEVER: cfg.CYCLE_NEVER,
            SERIAL_OUTPUT_DATA_NEEDED_CYCLES:
              cfg.SERIAL_OUTPUT_DATA_NEEDED_CYCLES,
            SERIAL_INPUT_FIRST_DATA_READY_CYCLES:
              cfg.SERIAL_INPUT_FIRST_DATA_READY_CYCLES,
            SERIAL_INPUT_DATA_READY_CYCLES: cfg.SERIAL_INPUT_DATA_READY_CYCLES,
            cycleTimedEventUpdate: cycleTimedEventUpdate,
            raisePokeyIrq: cfg.raisePokeyIrq,
            timerPeriodCpuCycles: pokeyTimerPeriodCpuCycles,
          })
        : null;
    if (!pokeySioApi) throw new Error("A8EPokeySio is not loaded");

    // --- POKEY audio (ported from Pokey.c; still simplified, but cycle-based) ---
    const POKEY_FP_ONE = 4294967296; // 1<<32 as an exact integer.
    const POKEY_MIX_GAIN = 0.75;
    const POKEY_DC_BLOCK_HZ = 20.0;
    const POKEY_AUDIO_RING_SIZE = 4096; // power-of-two
    const POKEY_AUDIO_TARGET_BUFFER_SAMPLES = 1024;
    const POKEY_AUDIO_ENABLE_ADAPTIVE_SYNC = true;
    const POKEY_AUDIO_MAX_ADJUST_DIVISOR = 200; // +/-0.5%
    const POKEY_AUDIO_FILL_DEADBAND_DIVISOR = 8; // +/-12.5% fill deadband
    const POKEY_AUDIO_CPS_SLEW_DIVISOR = 1000; // max cps delta per sync (~0.1%)

    function pokeyAudioCreateState(sampleRate) {
      const ringSize = POKEY_AUDIO_RING_SIZE;
      const st = {
        sampleRate: sampleRate || 48000,
        cpuHzBase: ATARI_CPU_HZ,
        cpuHz: ATARI_CPU_HZ,
        cyclesPerSampleFp: 0,
        cyclesPerSampleFpBase: 0,
        targetBufferSamples: POKEY_AUDIO_TARGET_BUFFER_SAMPLES,
        externalFillLevelSamples: -1,
        lastCycle: 0,
        samplePhaseFp: 0,
        sampleAccum: 0,
        sampleAccumCount: 0,
        mixGain: POKEY_MIX_GAIN,
        dcBlockR: 0.0,
        dcBlockX1: 0.0,
        dcBlockY1: 0.0,

        lfsr17: 0x1ffff,
        lfsr9: 0x01ff,
        lfsr5: 0x00,
        lfsr4: 0x00,
        hp1Latch: 0,
        hp2Latch: 0,

        audctl: 0x00,
        skctl: 0x00,

        channels: [
          {
            audf: 0,
            audc: 0,
            counter: 1,
            output: 0,
            clkDivCycles: 28,
            clkAccCycles: 0,
          },
          {
            audf: 0,
            audc: 0,
            counter: 1,
            output: 0,
            clkDivCycles: 28,
            clkAccCycles: 0,
          },
          {
            audf: 0,
            audc: 0,
            counter: 1,
            output: 0,
            clkDivCycles: 28,
            clkAccCycles: 0,
          },
          {
            audf: 0,
            audc: 0,
            counter: 1,
            output: 0,
            clkDivCycles: 28,
            clkAccCycles: 0,
          },
        ],

        ring: new Float32Array(ringSize),
        ringSize: ringSize,
        ringMask: ringSize - 1,
        ringRead: 0,
        ringWrite: 0,
        ringCount: 0,
        lastSample: 0.0,
      };

      pokeyAudioRecomputeCyclesPerSample(st);
      pokeyAudioRecomputeDcBlock(st);
      pokeyAudioRecomputeClocks(st.channels, st.audctl);
      return st;
    }

    function pokeyAudioRecomputeCyclesPerSample(st) {
      if (!st) return;
      const sr = st.sampleRate || 48000;
      const hz = st.cpuHz || ATARI_CPU_HZ;
      let cps = Math.floor((hz * POKEY_FP_ONE) / sr);
      if (cps < 1) cps = 1;
      st.cyclesPerSampleFpBase = cps;
      st.cyclesPerSampleFp = cps;
    }

    function pokeyAudioRecomputeDcBlock(st) {
      if (!st) return;
      let sr = st.sampleRate || 48000;
      if (sr < 1) sr = 1;
      let r = Math.exp((-2.0 * Math.PI * POKEY_DC_BLOCK_HZ) / sr);
      if (!(r >= 0.0)) r = 0.0;
      if (r >= 0.999999) r = 0.999999;
      st.dcBlockR = r;
    }

    function pokeyAudioApplyDcBlock(st, sample) {
      const out = sample - st.dcBlockX1 + st.dcBlockR * st.dcBlockY1;
      st.dcBlockX1 = sample;
      st.dcBlockY1 = out;
      return out;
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

    function pokeyAudioSetTurbo(st, turbo) {
      if (!st) return;
      st.cpuHz = (st.cpuHzBase || ATARI_CPU_HZ) * (turbo ? 4 : 1);
      pokeyAudioRecomputeCyclesPerSample(st);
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
      st.ringRead = 0;
      st.ringWrite = 0;
      st.ringCount = 0;
      st.lastSample = 0.0;
    }

    function pokeyAudioResetState(st) {
      if (!st) return;
      st.lastCycle = 0;
      st.samplePhaseFp = 0;
      st.sampleAccum = 0;
      st.sampleAccumCount = 0;
      st.mixGain = POKEY_MIX_GAIN;
      st.dcBlockX1 = 0.0;
      st.dcBlockY1 = 0.0;
      st.lfsr17 = 0x1ffff;
      st.lfsr9 = 0x01ff;
      st.lfsr5 = 0x00;
      st.lfsr4 = 0x00;
      st.hp1Latch = 0;
      st.hp2Latch = 0;
      st.audctl = 0x00;
      st.skctl = 0x00;
      for (let i = 0; i < 4; i++) {
        const ch = st.channels[i];
        ch.audf = 0;
        ch.audc = 0;
        ch.counter = 1;
        ch.output = 0;
        ch.clkDivCycles = 28;
        ch.clkAccCycles = 0;
      }
      pokeyAudioRecomputeClocks(st.channels, st.audctl);
      pokeyAudioClear(st);
    }

    function pokeyAudioRecomputeClocks(channels, audctl) {
      const base = audctl & 0x01 ? CYCLES_PER_LINE : 28;
      channels[0].clkDivCycles = audctl & 0x40 ? 1 : base;
      channels[1].clkDivCycles = base;
      channels[2].clkDivCycles = audctl & 0x20 ? 1 : base;
      channels[3].clkDivCycles = base;
    }

    // Polynomial counter steps; match PokeyAudio_Poly*Step() in Pokey.c.
    function pokeyPoly4Step(l4) {
      return ((l4 << 1) | (~(((l4 >>> 2) ^ (l4 >>> 3)) & 1) & 1)) & 0x0f;
    }

    function pokeyPoly5Step(l5) {
      return ((l5 << 1) | (~(((l5 >>> 2) ^ (l5 >>> 4)) & 1) & 1)) & 0x1f;
    }

    function pokeyPoly9Step(l9) {
      return ((l9 >>> 1) | (((l9 ^ (l9 >>> 5)) & 1) << 8)) & 0x1ff;
    }

    function pokeyPoly17Step(l17) {
      const in8 = ((l17 >>> 8) ^ (l17 >>> 13)) & 1;
      const in0 = l17 & 1;
      l17 = l17 >>> 1;
      l17 = (l17 & 0xff7f) | (in8 << 7);
      return ((l17 & 0xffff) | (in0 << 16)) & 0x1ffff;
    }

    // Advance a counter by n steps; an N-bit counter repeats every 2^N - 1
    // steps (AHRM 5.5).
    function pokeyPolyAdvance(value, n, period, step) {
      for (let i = n % period; i > 0; i--) value = step(value);
      return value;
    }

    function pokeyAudioPolyStep(st) {
      st.lfsr4 = pokeyPoly4Step(st.lfsr4);
      st.lfsr5 = pokeyPoly5Step(st.lfsr5);
      st.lfsr9 = pokeyPoly9Step(st.lfsr9);
      st.lfsr17 = pokeyPoly17Step(st.lfsr17);
    }

    function pokeyAudioPoly17Bit(st, audctl) {
      return (audctl & 0x80 ? st.lfsr9 : st.lfsr17) & 1 & 1;
    }

    function pokeyAudioChannelClockOut(st, ch, audctl) {
      const audc = ch.audc & 0xff;
      const volOnly = (audc & 0x10) !== 0;
      if (volOnly) {
        ch.output = 1;
        return;
      }

      const dist = (audc >>> 5) & 0x07;
      if (dist <= 3) {
        if ((st.lfsr5 & 1) === 0) return;
      }

      switch (dist) {
        case 0:
        case 4:
          ch.output = pokeyAudioPoly17Bit(st, audctl) & 1;
          break;
        case 2:
        case 6:
          ch.output = st.lfsr4 & 1;
          break;
        default:
          ch.output = (ch.output ^ 1) & 1;
          break;
      }
    }

    function pokeyAudioChannelTick(st, ch, audctl) {
      if (ch.counter > 0) ch.counter = (ch.counter - 1) | 0;
      if (ch.counter !== 0) return 0;

      let reload = ((ch.audf & 0xff) + 1) | 0;
      if (ch === st.channels[0] && audctl & 0x40)
        {reload = ((ch.audf & 0xff) + 4) | 0;}
      if (ch === st.channels[2] && audctl & 0x20)
        {reload = ((ch.audf & 0xff) + 4) | 0;}
      if (!reload) reload = 1;
      ch.counter = reload;

      pokeyAudioChannelClockOut(st, ch, audctl);
      return 1;
    }

    function pokeyAudioPairTick(st, chLow, chHigh, audctl) {
      const period = (((chHigh.audf & 0xff) << 8) | (chLow.audf & 0xff)) >>> 0;

      if (chHigh.counter > 0) chHigh.counter = (chHigh.counter - 1) | 0;
      if (chHigh.counter !== 0) return 0;

      let reload = (period + 1) >>> 0;
      if (chLow === st.channels[0] && audctl & 0x40)
        {reload = (period + 7) >>> 0;}
      if (chLow === st.channels[2] && audctl & 0x20)
        {reload = (period + 7) >>> 0;}
      if (!reload) reload = 1;
      chHigh.counter = reload | 0;

      pokeyAudioChannelClockOut(st, chHigh, audctl);
      return 1;
    }

    function pokeyAudioStepCpuCycle(st) {
      const audctl = st.audctl & 0xff;
      const pair12 = (audctl & 0x10) !== 0;
      const pair34 = (audctl & 0x08) !== 0;
      let pulse2 = 0;
      let pulse3 = 0;
      // Initialization mode (SKCTL bits 0-1 = 0) holds the polynomial counters
      // and the 15/64 kHz clocks in reset; channels clocked at 1.79 MHz keep
      // counting (AHRM 5.2).
      const init = (st.skctl & 0x03) === 0;

      if (!init) pokeyAudioPolyStep(st);

      if (pair12) {
        if (st.channels[0].clkDivCycles === 1) {
          pokeyAudioPairTick(st, st.channels[0], st.channels[1], audctl);
        } else if (!init) {
          st.channels[0].clkAccCycles = (st.channels[0].clkAccCycles + 1) | 0;
          if (st.channels[0].clkAccCycles >= st.channels[0].clkDivCycles) {
            st.channels[0].clkAccCycles =
              (st.channels[0].clkAccCycles - st.channels[0].clkDivCycles) | 0;
            pokeyAudioPairTick(st, st.channels[0], st.channels[1], audctl);
          }
        }
      } else {
        for (let i = 0; i < 2; i++) {
          const ch = st.channels[i];
          if (ch.clkDivCycles === 1) {
            pokeyAudioChannelTick(st, ch, audctl);
            continue;
          }
          if (init) continue;
          ch.clkAccCycles = (ch.clkAccCycles + 1) | 0;
          if (ch.clkAccCycles >= ch.clkDivCycles) {
            ch.clkAccCycles = (ch.clkAccCycles - ch.clkDivCycles) | 0;
            pokeyAudioChannelTick(st, ch, audctl);
          }
        }
      }

      if (pair34) {
        // In 16-bit pair mode ch3 is a prescaler; only ch4 (chHigh) independently
        // underflows.  pulse2 (ch3 clock used for HP filter on ch1) stays 0.
        if (st.channels[2].clkDivCycles === 1) {
          pulse3 = pokeyAudioPairTick(
            st,
            st.channels[2],
            st.channels[3],
            audctl,
          );
        } else if (!init) {
          st.channels[2].clkAccCycles = (st.channels[2].clkAccCycles + 1) | 0;
          if (st.channels[2].clkAccCycles >= st.channels[2].clkDivCycles) {
            st.channels[2].clkAccCycles =
              (st.channels[2].clkAccCycles - st.channels[2].clkDivCycles) | 0;
            pulse3 = pokeyAudioPairTick(
              st,
              st.channels[2],
              st.channels[3],
              audctl,
            );
          }
        }
      } else {
        for (let j = 2; j < 4; j++) {
          const ch2 = st.channels[j];
          if (ch2.clkDivCycles === 1) {
            const pulse = pokeyAudioChannelTick(st, ch2, audctl);
            if (j === 2) pulse2 = pulse;
            else pulse3 = pulse;
            continue;
          }
          if (init) continue;
          ch2.clkAccCycles = (ch2.clkAccCycles + 1) | 0;
          if (ch2.clkAccCycles >= ch2.clkDivCycles) {
            ch2.clkAccCycles = (ch2.clkAccCycles - ch2.clkDivCycles) | 0;
            const pulseOut = pokeyAudioChannelTick(st, ch2, audctl);
            if (j === 2) pulse2 = pulseOut;
            else pulse3 = pulseOut;
          }
        }
      }

      if (pulse2 && audctl & 0x04) st.hp1Latch = st.channels[0].output & 1;
      if (pulse3 && audctl & 0x02) st.hp2Latch = st.channels[1].output & 1;
    }

    // Channel DAC output in 0.01 V steps: the volume bits weigh 0.12, 0.26,
    // 0.56 and 1.12 V (AHRM E.2).
    const POKEY_CHAN_LEVEL = [
      0, 12, 26, 38, 56, 68, 82, 94, 112, 124, 138, 150, 168, 180, 194, 206,
    ];
    const POKEY_MIX_LEVEL_MAX = 206 * 4;
    // The summed DAC output saturates (AHRM E.2): linear up to 14% of the
    // four-channel maximum, then exponential. Maps the level sum to 0..1.
    const POKEY_MIX_OUTPUT = new Float32Array(POKEY_MIX_LEVEL_MAX + 1);
    for (let i = 0; i <= POKEY_MIX_LEVEL_MAX; i++) {
      const x = i / POKEY_MIX_LEVEL_MAX;
      POKEY_MIX_OUTPUT[i] =
        x <= 0.14
          ? 2.171 * x
          : 2.171 * (0.14 + (1 - Math.exp(-2.85 * (x - 0.14))) / 2.85);
    }

    function pokeyAudioMixCycleSample(st) {
      const audctl = st.audctl & 0xff;
      const pair12 = (audctl & 0x10) !== 0;
      const pair34 = (audctl & 0x08) !== 0;
      const twoTone = (st.skctl & 0x08) !== 0;
      let sum = 0;

      for (let i = 0; i < 4; i++) {
        if (i === 0 && pair12) continue;
        if (i === 2 && pair34) continue;

        const ch = st.channels[i];
        const audc = ch.audc & 0xff;
        const vol = audc & 0x0f;
        if (!vol) continue;

        const volOnly = (audc & 0x10) !== 0;
        let bit = volOnly ? 1 : ch.output & 1;

        // Two-tone mode (SKCTL bit 3): ch1 output ANDed with ch2 flip-flop.
        if (i === 0 && twoTone) bit &= st.channels[1].output & 1;

        if (!volOnly) {
          if (i === 0 && audctl & 0x04) bit ^= st.hp1Latch & 1;
          if (i === 1 && audctl & 0x02) bit ^= st.hp2Latch & 1;
        }

        sum += POKEY_CHAN_LEVEL[vol] * bit;
      }

      return POKEY_MIX_OUTPUT[sum];
    }

    function pokeyAudioNextPulseCycles(counter, clockCh, init) {
      let c = counter | 0;
      if (c < 1) c = 1;
      const div = clockCh.clkDivCycles | 0;
      if (div <= 1) return c;
      if (init) return 0x7fffffff; // 15/64 kHz clocks stopped
      const acc = clockCh.clkAccCycles | 0;
      let firstTick = (div - acc) | 0;
      if (firstTick < 1) firstTick = 1;
      return firstTick + (c - 1) * div;
    }

    function pokeyAudioCyclesUntilNextEvent(st) {
      const audctl = st.audctl & 0xff;
      const pair12 = (audctl & 0x10) !== 0;
      const pair34 = (audctl & 0x08) !== 0;
      const init = (st.skctl & 0x03) === 0;
      let next = 0x7fffffff;

      if (pair12) {
        const n12 = pokeyAudioNextPulseCycles(
          st.channels[1].counter | 0,
          st.channels[0],
          init,
        );
        if (n12 < next) next = n12;
      } else {
        const n0 = pokeyAudioNextPulseCycles(
          st.channels[0].counter | 0,
          st.channels[0],
          init,
        );
        const n1 = pokeyAudioNextPulseCycles(
          st.channels[1].counter | 0,
          st.channels[1],
          init,
        );
        if (n0 < next) next = n0;
        if (n1 < next) next = n1;
      }

      if (pair34) {
        const n34 = pokeyAudioNextPulseCycles(
          st.channels[3].counter | 0,
          st.channels[2],
          init,
        );
        if (n34 < next) next = n34;
      } else {
        const n2 = pokeyAudioNextPulseCycles(
          st.channels[2].counter | 0,
          st.channels[2],
          init,
        );
        const n3 = pokeyAudioNextPulseCycles(
          st.channels[3].counter | 0,
          st.channels[3],
          init,
        );
        if (n2 < next) next = n2;
        if (n3 < next) next = n3;
      }

      if (next < 1) next = 1;
      return next;
    }

    function pokeyAudioAdvanceClockNoPulse(ch, cycles, init) {
      if (!cycles) return 0;
      const div = ch.clkDivCycles | 0;
      if (div <= 1) return cycles;
      if (init) return 0; // 15/64 kHz clocks stopped
      const acc = (ch.clkAccCycles | 0) + cycles;
      const ticks = Math.floor(acc / div);
      ch.clkAccCycles = (acc - ticks * div) | 0;
      return ticks;
    }

    function pokeyAudioCounterDecrementNoPulse(counter, ticks) {
      if (!ticks) return counter | 0;
      let next = (counter | 0) - (ticks | 0);
      if (next < 1) next = 1;
      return next | 0;
    }

    function pokeyAudioPolyAdvance(st, n) {
      st.lfsr4 = pokeyPolyAdvance(st.lfsr4, n, 15, pokeyPoly4Step);
      st.lfsr5 = pokeyPolyAdvance(st.lfsr5, n, 31, pokeyPoly5Step);
      st.lfsr9 = pokeyPolyAdvance(st.lfsr9, n, 511, pokeyPoly9Step);
      st.lfsr17 = pokeyPolyAdvance(st.lfsr17, n, 131071, pokeyPoly17Step);
    }

    function pokeyAudioFastForwardNoPulse(st, cycles) {
      if (!cycles) return;
      const n = cycles;
      if (n < 1) return;

      const init = (st.skctl & 0x03) === 0;
      if (!init) pokeyAudioPolyAdvance(st, n);

      const audctl = st.audctl & 0xff;
      const pair12 = (audctl & 0x10) !== 0;
      const pair34 = (audctl & 0x08) !== 0;

      if (pair12) {
        const ticks12 = pokeyAudioAdvanceClockNoPulse(st.channels[0], n, init);
        st.channels[1].counter = pokeyAudioCounterDecrementNoPulse(
          st.channels[1].counter,
          ticks12,
        );
      } else {
        for (let c = 0; c < 2; c++) {
          const ch = st.channels[c];
          const ticks = pokeyAudioAdvanceClockNoPulse(ch, n, init);
          ch.counter = pokeyAudioCounterDecrementNoPulse(ch.counter, ticks);
        }
      }

      if (pair34) {
        const ticks34 = pokeyAudioAdvanceClockNoPulse(st.channels[2], n, init);
        st.channels[3].counter = pokeyAudioCounterDecrementNoPulse(
          st.channels[3].counter,
          ticks34,
        );
      } else {
        for (let c2 = 2; c2 < 4; c2++) {
          const ch2 = st.channels[c2];
          const ticks2 = pokeyAudioAdvanceClockNoPulse(ch2, n, init);
          ch2.counter = pokeyAudioCounterDecrementNoPulse(ch2.counter, ticks2);
        }
      }
    }

    function pokeyAudioFinalizeSample(st, sample) {
      let out = sample * st.mixGain;
      out = pokeyAudioApplyDcBlock(st, out);
      if (out > 1.0) out = 1.0;
      else if (out < -1.0) out = -1.0;
      return out;
    }

    function pokeyAudioReloadDividerCounters(st) {
      if (!st) return;

      if (st.audctl & 0x10) {
        const p12 =
          (((st.channels[1].audf & 0xff) << 8) |
            (st.channels[0].audf & 0xff)) >>>
          0;
        st.channels[1].counter = st.audctl & 0x40 ? p12 + 7 : p12 + 1;
      } else {
        st.channels[0].counter =
          st.audctl & 0x40
            ? (st.channels[0].audf & 0xff) + 4
            : (st.channels[0].audf & 0xff) + 1;
        st.channels[1].counter = ((st.channels[1].audf & 0xff) + 1) | 0;
      }

      if (st.audctl & 0x08) {
        const p34 =
          (((st.channels[3].audf & 0xff) << 8) |
            (st.channels[2].audf & 0xff)) >>>
          0;
        st.channels[3].counter = st.audctl & 0x20 ? p34 + 7 : p34 + 1;
      } else {
        st.channels[2].counter =
          st.audctl & 0x20
            ? (st.channels[2].audf & 0xff) + 4
            : (st.channels[2].audf & 0xff) + 1;
        st.channels[3].counter = ((st.channels[3].audf & 0xff) + 1) | 0;
      }
    }

    function pokeyAudioOnRegisterWrite(st, addr, v) {
      if (!st) return;

      switch (addr & 0xffff) {
        case IO_AUDF1_POT0:
          st.channels[0].audf = v & 0xff;
          break;
        case IO_AUDF2_POT2:
          st.channels[1].audf = v & 0xff;
          break;
        case IO_AUDF3_POT4:
          st.channels[2].audf = v & 0xff;
          break;
        case IO_AUDF4_POT6:
          st.channels[3].audf = v & 0xff;
          break;

        case IO_AUDC1_POT1:
          st.channels[0].audc = v & 0xff;
          break;
        case IO_AUDC2_POT3:
          st.channels[1].audc = v & 0xff;
          break;
        case IO_AUDC3_POT5:
          st.channels[2].audc = v & 0xff;
          break;
        case IO_AUDC4_POT7:
          st.channels[3].audc = v & 0xff;
          break;

        case IO_AUDCTL_ALLPOT: {
          st.audctl = v & 0xff;
          pokeyAudioRecomputeClocks(st.channels, st.audctl);
          break;
        }

        case IO_STIMER_KBCODE: {
          // STIMER restarts POKEY timers/dividers and is used for phase sync.
          for (let r = 0; r < 4; r++) st.channels[r].clkAccCycles = 0;
          pokeyAudioReloadDividerCounters(st);
          break;
        }

        case IO_SKCTL_SKSTAT: {
          const oldSk = st.skctl & 0xff;
          st.skctl = v & 0xff;
          if ((oldSk ^ st.skctl) & 0x03 && (st.skctl & 0x03) === 0) {
            // Hold RNG/audio in reset: restart polynomials and prescalers.
            st.lfsr17 = 0x1ffff;
            st.lfsr9 = 0x01ff;
            st.lfsr5 = 0x00;
            st.lfsr4 = 0x00;
            for (let i = 0; i < 4; i++) st.channels[i].clkAccCycles = 0;
            st.hp1Latch = 0;
            st.hp2Latch = 0;
          }
          break;
        }

        default:
          break;
      }
    }

    function pokeyAudioSync(ctx, st, cycleCounter) {
      if (!ctx || !st) return;
      if (!ctx.ioData) return;

      const target = cycleCounter;

      if (target <= st.lastCycle) return;

      let tmp = st._tmpOut;
      if (!tmp || tmp.length !== 512) tmp = st._tmpOut = new Float32Array(512);

      let tmpCount = 0;
      let cur = st.lastCycle;
      const cpsBase = st.cyclesPerSampleFpBase || st.cyclesPerSampleFp;
      let cps = cpsBase;
      if (POKEY_AUDIO_ENABLE_ADAPTIVE_SYNC) {
        let targetFill = st.targetBufferSamples | 0;
        if (targetFill <= 0) targetFill = 1;
        let fillLevel = st.ringCount | 0;
        if ((st.externalFillLevelSamples | 0) >= 0)
          {fillLevel += st.externalFillLevelSamples | 0;}
        let fillDelta = fillLevel - targetFill;
        let fillDeadband = (targetFill / POKEY_AUDIO_FILL_DEADBAND_DIVISOR) | 0;
        if (fillDeadband < 64) fillDeadband = 64;
        if (fillDelta > -fillDeadband && fillDelta < fillDeadband) fillDelta = 0;
        if (fillDelta > targetFill) fillDelta = targetFill;
        else if (fillDelta < -targetFill) fillDelta = -targetFill;
        let maxAdjust = Math.floor(cpsBase / POKEY_AUDIO_MAX_ADJUST_DIVISOR);
        if (maxAdjust < 1) maxAdjust = 1;
        const adjust = Math.trunc((fillDelta * maxAdjust) / targetFill);
        let desiredCps = cpsBase + adjust;
        if (desiredCps < cpsBase - maxAdjust) desiredCps = cpsBase - maxAdjust;
        else if (desiredCps > cpsBase + maxAdjust) desiredCps = cpsBase + maxAdjust;
        let cpsSlew = Math.floor(cpsBase / POKEY_AUDIO_CPS_SLEW_DIVISOR);
        if (cpsSlew < 1) cpsSlew = 1;
        const cpsPrev = st.cyclesPerSampleFp > 0 ? st.cyclesPerSampleFp : cpsBase;
        if (desiredCps > cpsPrev + cpsSlew) cps = cpsPrev + cpsSlew;
        else if (desiredCps < cpsPrev - cpsSlew) cps = cpsPrev - cpsSlew;
        else cps = desiredCps;
      }
      if (cps < 1) cps = 1;
      st.cyclesPerSampleFp = cps;
      let samplePhase = st.samplePhaseFp;
      if (target - cur > POKEY_AUDIO_MAX_CATCHUP_CYCLES) {
        // Skip the audio of a long gap, but keep RANDOM on the machine clock.
        pokeyAudioFastForwardNoPulse(
          st,
          target - POKEY_AUDIO_MAX_CATCHUP_CYCLES - cur,
        );
        cur = target - POKEY_AUDIO_MAX_CATCHUP_CYCLES;
      }

      while (cur < target) {
        const remaining = target - cur;
        let runCycles = remaining;
        const nextEvent = pokeyAudioCyclesUntilNextEvent(st);
        if (nextEvent < runCycles) runCycles = nextEvent;

        const level = pokeyAudioMixCycleSample(st);
        let left = runCycles;

        while (left > 0) {
          const cyclesNeededFp = cps - samplePhase;
          let batchFp = POKEY_FP_ONE * left;

          if (batchFp < cyclesNeededFp) {
            st.sampleAccum += level * batchFp;
            samplePhase += batchFp;
            left = 0;
          } else {
            st.sampleAccum += level * cyclesNeededFp;
            tmp[tmpCount++] = pokeyAudioFinalizeSample(st, st.sampleAccum / cps);
            if (tmpCount === tmp.length) {
              pokeyAudioRingWrite(st, tmp, tmpCount);
              tmpCount = 0;
            }

            batchFp -= cyclesNeededFp;
            while (batchFp >= cps) {
              tmp[tmpCount++] = pokeyAudioFinalizeSample(st, level);
              if (tmpCount === tmp.length) {
                pokeyAudioRingWrite(st, tmp, tmpCount);
                tmpCount = 0;
              }
              batchFp -= cps;
            }

            st.sampleAccum = level * batchFp;
            samplePhase = batchFp;
            left = 0;
          }
        }

        if (runCycles === nextEvent) {
          if (runCycles > 1) pokeyAudioFastForwardNoPulse(st, runCycles - 1);
          pokeyAudioStepCpuCycle(st);
        } else {
          pokeyAudioFastForwardNoPulse(st, runCycles);
        }

        cur += runCycles;
      }

      if (tmpCount) pokeyAudioRingWrite(st, tmp, tmpCount);

      st.samplePhaseFp = samplePhase;
      st.lastCycle = target;
    }

    function pokeyAudioConsume(st, out) {
      if (!st || !out) return;
      const got = pokeyAudioRingRead(st, out, out.length | 0);
      if (got > 0) st.lastSample = out[got - 1] || 0.0;
      const hold = st.lastSample || 0.0;
      for (let i = got; i < out.length; i++) {
        out[i] = hold;
      }
      st.lastSample = hold || 0.0;
    }

    // Brings the 9- and 17-bit counters behind RANDOM up to date; they shift
    // every machine cycle (AHRM 5.5).
    function pokeySyncLfsr17(ctx) {
      const io = ctx.ioData;
      const now = ctx.cycleCounter;

      // Keep RANDOM consistent with the audio poly state when audio is enabled.
      if (io.pokeyAudio) {
        pokeyAudioSync(ctx, io.pokeyAudio, now);
        io.pokeyLfsr17 = io.pokeyAudio.lfsr17 & 0x1ffff;
        io.pokeyLfsr9 = io.pokeyAudio.lfsr9 & 0x1ff;
        io.pokeyLfsr17LastCycle = now;
        return;
      }

      const skctl = ctx.sram[IO_SKCTL_SKSTAT] & 0xff;
      if ((skctl & 0x03) === 0) {
        // SKCTL bits0..1 == 0 holds RNG/audio in reset.
        io.pokeyLfsr17 = 0x1ffff;
        io.pokeyLfsr9 = 0x1ff;
        io.pokeyLfsr17LastCycle = now;
        return;
      }

      const last = Math.min(io.pokeyLfsr17LastCycle, now);
      const delta = now - last;
      io.pokeyLfsr17 = pokeyPolyAdvance(io.pokeyLfsr17, delta, 131071, pokeyPoly17Step);
      io.pokeyLfsr9 = pokeyPolyAdvance(io.pokeyLfsr9, delta, 511, pokeyPoly9Step);
      io.pokeyLfsr17LastCycle = now;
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

    function pokeyPotPrepareSkctlWrite(ctx) {
      const io = ctx.ioData;
      if (!io || !io.pokeyPotScanActive) return;
      pokeyPotUpdate(ctx);
      if (io.pokeyPotScanActive) io.pokeyPotScanLastCycle = ctx.cycleCounter;
    }

    function pokeyPotStartScan(ctx) {
      const io = ctx.ioData;
      if (!io) return;
      io.pokeyPotScanActive = true;
      io.pokeyPotScanLastCycle = ctx.cycleCounter;
      io.pokeyPotScanTerminalCycle = CYCLE_NEVER;
      io.pokeyPotCounter = 0;
      io.pokeyPotLatched.fill(0);

      for (let i = 0; i < 8; i++) ctx.ram[(IO_AUDF1_POT0 + i) & 0xffff] = 0x00;
      ctx.ram[IO_AUDCTL_ALLPOT] = 0xff;
    }

    function pokeyPotUpdate(ctx) {
      const io = ctx.ioData;
      if (!io || !io.pokeyPotScanActive) return;

      const now = ctx.cycleCounter;
      if (now < io.pokeyPotScanLastCycle) io.pokeyPotScanLastCycle = now;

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

    // Timer periods follow AHRM 5.3: AUDF = N is a divisor of N + 1, so $00 is
    // the shortest period. A 1.79 MHz timer takes N + 4 cycles (N + 7 linked);
    // a 15/64 kHz timer takes N + 1 clock ticks, with N = AUDF(low) +
    // 256 * AUDF(high) for a linked pair. Matches Pokey_TimerPeriodCpuCycles().
    function pokeyTimerPeriodCpuCycles(ctx, timer) {
      const sram = ctx.sram;
      const audctl = sram[IO_AUDCTL_ALLPOT] & 0xff;
      let linked, fast, n;

      if (timer === 1) {
        // In 16-bit mode (ch1+ch2), timer1 has no independent divider output.
        if (audctl & 0x10) return 0;
        linked = false;
        fast = (audctl & 0x40) !== 0;
        n = sram[IO_AUDF1_POT0] & 0xff;
      } else if (timer === 2) {
        linked = (audctl & 0x10) !== 0;
        fast = linked && (audctl & 0x40) !== 0;
        n = sram[IO_AUDF2_POT2] & 0xff;
        if (linked) n = (n << 8) | (sram[IO_AUDF1_POT0] & 0xff);
      } else if (timer === 4) {
        linked = (audctl & 0x08) !== 0;
        fast = linked && (audctl & 0x20) !== 0;
        n = sram[IO_AUDF4_POT6] & 0xff;
        if (linked) n = (n << 8) | (sram[IO_AUDF3_POT4] & 0xff);
      } else {
        return 0;
      }

      if (fast) return n + (linked ? 7 : 4);

      // Initialization mode stops the 15/64 kHz clocks (AHRM 5.2).
      if ((sram[IO_SKCTL_SKSTAT] & 0x03) === 0) return 0;

      return (n + 1) * (audctl & 0x01 ? CYCLES_PER_LINE : 28);
    }

    function pokeyRestartTimers(ctx) {
      const io = ctx.ioData;
      const now = ctx.cycleCounter;

      const p1 = pokeyTimerPeriodCpuCycles(ctx, 1);
      io.timer1Cycle = p1 ? now + p1 : CYCLE_NEVER;

      const p2 = pokeyTimerPeriodCpuCycles(ctx, 2);
      io.timer2Cycle = p2 ? now + p2 : CYCLE_NEVER;

      const p4 = pokeyTimerPeriodCpuCycles(ctx, 4);
      io.timer4Cycle = p4 ? now + p4 : CYCLE_NEVER;

      cycleTimedEventUpdate(ctx);
    }

    // POKEY counters always run (AHRM 5.3), but a timer whose period was 0
    // at the last STIMER (AUDF=0, a linked low channel or initialization
    // mode) is parked at CYCLE_NEVER. Start such timers once AUDF, AUDCTL or
    // SKCTL gives them a period, without touching running timers' phase.
    function pokeyArmInactiveTimers(ctx) {
      const io = ctx.ioData;
      const now = ctx.cycleCounter;
      let changed = false;

      const p1 = pokeyTimerPeriodCpuCycles(ctx, 1);
      if (io.timer1Cycle === CYCLE_NEVER && p1) {
        io.timer1Cycle = now + p1;
        changed = true;
      }

      const p2 = pokeyTimerPeriodCpuCycles(ctx, 2);
      if (io.timer2Cycle === CYCLE_NEVER && p2) {
        io.timer2Cycle = now + p2;
        changed = true;
      }

      const p4 = pokeyTimerPeriodCpuCycles(ctx, 4);
      if (io.timer4Cycle === CYCLE_NEVER && p4) {
        io.timer4Cycle = now + p4;
        changed = true;
      }

      if (changed) cycleTimedEventUpdate(ctx);
    }

    return {
      createState: pokeyAudioCreateState,
      setTargetBufferSamples: pokeyAudioSetTargetBufferSamples,
      setFillLevelHint: pokeyAudioSetFillLevelHint,
      setTurbo: pokeyAudioSetTurbo,
      drain: pokeyAudioDrain,
      clear: pokeyAudioClear,
      resetState: pokeyAudioResetState,
      onRegisterWrite: pokeyAudioOnRegisterWrite,
      sync: pokeyAudioSync,
      consume: pokeyAudioConsume,
      syncLfsr17: pokeySyncLfsr17,
      potPrepareSkctlWrite: pokeyPotPrepareSkctlWrite,
      potStartScan: pokeyPotStartScan,
      potUpdate: pokeyPotUpdate,
      timerPeriodCpuCycles: pokeyTimerPeriodCpuCycles,
      restartTimers: pokeyRestartTimers,
      armInactiveTimers: pokeyArmInactiveTimers,
      seroutWrite: pokeySioApi.seroutWrite,
      serinRead: pokeySioApi.serinRead,
      serialInputSync: pokeySioApi.serialInputSync,
      serialReset: pokeySioApi.serialReset,
    };
  }

  window.A8EPokeyAudio = {
    createApi: createApi,
  };
})();

