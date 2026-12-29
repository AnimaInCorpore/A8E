# Audio

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `jsA8E/js/core/pokey.js`, `jsA8E/js/audio/runtime.js`, `jsA8E/js/audio/worklet.js`
- Purpose: bring POKEY's sound to the browser with little delay.
- Status: verified on 2026-12-29 (`implemented`; pitch and speed measured in Chrome and Firefox).
- Model: channels, mixer, amplifier stages and the speaker line are described in the [hardware model](../HARDWARE_MODEL.md#pokey).
- Notes:
  - `pokey.sync` renders samples up to a cycle, so a register write takes effect on its own cycle. Without an audio context the timers still run.
  - `AudioWorklet` plays the samples; `ScriptProcessorNode` is the fallback for old browsers.
  - The fill level of the queue steers the sample length by at most 0.5 %. The deadband and the slow change keep the pitch steady.
  - Turbo makes a sample cover four times the cycles instead of playing four times the samples.
- Issues: the `ScriptProcessorNode` fallback has more delay.
- Todo: none.
