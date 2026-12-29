(function () {
  "use strict";

  function createApi(cfg) {
    const CYCLE_NEVER = cfg.CYCLE_NEVER;

    function createRuntime(opts) {
      const machine = opts.machine;
      const getAudioEnabled = opts.getAudioEnabled;
      const getTurbo = opts.getTurbo;
      const pokeyAudioCreateState = opts.pokeyAudioCreateState;
      const pokeyAudioSetTargetBufferSamples =
        opts.pokeyAudioSetTargetBufferSamples;
      const pokeyAudioSetFillLevelHint = opts.pokeyAudioSetFillLevelHint;
      const pokeyAudioSetTurbo = opts.pokeyAudioSetTurbo;
      const pokeyAudioResetState = opts.pokeyAudioResetState;
      const pokeyAudioSync = opts.pokeyAudioSync;
      const pokeyAudioConsume = opts.pokeyAudioConsume;

      function ensureAudio() {
        if (!getAudioEnabled()) return;
        if (machine.audioCtx) return;
        const AC = window.AudioContext || window.webkitAudioContext;
        if (!AC) return;
        machine.audioCtx = new AC();
        machine.audioState = pokeyAudioCreateState(machine.audioCtx.sampleRate);
        pokeyAudioResetState(machine.audioState);
        pokeyAudioSetTurbo(machine.audioState, !!getTurbo());
        if (pokeyAudioSetFillLevelHint)
          {pokeyAudioSetFillLevelHint(machine.audioState, -1);}
        machine.audioQueuedSamples = 0;
        machine.audioWorkletMaxQueuedSamples = 0;
        machine.audioFillLevelSmoothed = -1;
        machine.audioTurbo = !!getTurbo();
        // Samples start now; skip what ran without audio.
        pokeyAudioSync(machine.ctx, machine.ctx.cycleCounter);
        machine.ctx.ioData.pokeyAudio = machine.audioState;

        function setupScriptProcessor() {
          if (!machine.audioCtx) return;
          // ScriptProcessorNode fallback for older browsers.
          const node = machine.audioCtx.createScriptProcessor(512, 0, 1);
          if (machine.audioState) {
            pokeyAudioSetTargetBufferSamples(
              machine.audioState,
              node.bufferSize | 0,
            );
            if (pokeyAudioSetFillLevelHint)
              {pokeyAudioSetFillLevelHint(machine.audioState, -1);}
          }
          node.onaudioprocess = function (e) {
            const out = e.outputBuffer.getChannelData(0);
            try {
              if (!machine.running || !machine.audioState) {
                out.fill(0.0);
                return;
              }
              pokeyAudioSync(machine.ctx, machine.ctx.cycleCounter);
              pokeyAudioConsume(machine.audioState, out);
            } catch {
              out.fill(0.0);
            }
          };
          node.connect(machine.audioCtx.destination);
          machine.audioNode = node;
          machine.audioMode = "script";
        }

        // Prefer AudioWorklet when available.
        if (machine.audioCtx.audioWorklet && window.AudioWorkletNode) {
          machine.audioMode = "loading";
          machine.audioCtx.audioWorklet
            .addModule("js/audio/worklet.js")
            .then(function () {
              if (!machine.audioCtx || !getAudioEnabled()) return;
              const queueTarget =
                (machine.audioCtx.sampleRate / 40) | 0 || 1024;
              const synthTarget = (queueTarget + 512) | 0;
              const maxQueuedSamples =
                (machine.audioCtx.sampleRate / 8) | 0 || 6144;
              const node = new window.AudioWorkletNode(
                machine.audioCtx,
                "a8e-sample-queue",
                {
                  numberOfInputs: 0,
                  numberOfOutputs: 1,
                  outputChannelCount: [1],
                },
              );
              if (machine.audioState) {
                pokeyAudioSetTargetBufferSamples(
                  machine.audioState,
                  synthTarget,
                );
                if (pokeyAudioSetFillLevelHint)
                  {pokeyAudioSetFillLevelHint(machine.audioState, queueTarget);}
                machine.audioFillLevelSmoothed = queueTarget;
              }
              machine.audioQueuedSamples = 0;
              machine.audioWorkletMaxQueuedSamples = maxQueuedSamples;
              node.port.onmessage = function (e) {
                const msg = e && e.data ? e.data : null;
                if (
                  !msg ||
                  msg.type !== "status" ||
                  !machine.audioState ||
                  !pokeyAudioSetFillLevelHint
                )
                  {return;}
                if (typeof msg.queuedSamples !== "number") return;
                const queued = msg.queuedSamples | 0;
                machine.audioQueuedSamples = queued;
                if ((machine.audioFillLevelSmoothed | 0) < 0) {
                  machine.audioFillLevelSmoothed = queued;
                } else {
                  machine.audioFillLevelSmoothed =
                    ((machine.audioFillLevelSmoothed * 3 + queued) / 4) | 0;
                }
                pokeyAudioSetFillLevelHint(
                  machine.audioState,
                  machine.audioFillLevelSmoothed | 0,
                );
              };
              try {
                node.port.postMessage({
                  type: "config",
                  maxQueuedSamples: maxQueuedSamples,
                });
              } catch {
                // ignore
              }
              node.connect(machine.audioCtx.destination);
              machine.audioNode = node;
              machine.audioMode = "worklet";
              try {
                node.port.postMessage({ type: "clear" });
                machine.audioQueuedSamples = 0;
                if (machine.audioState && pokeyAudioSetFillLevelHint)
                  {pokeyAudioSetFillLevelHint(machine.audioState, 0);}
              } catch {
                // ignore
              }
            })
            .catch(function () {
              setupScriptProcessor();
            });
        } else {
          setupScriptProcessor();
        }
      }

      function stopAudio() {
        if (!machine.audioCtx) return;
        try {
          if (
            machine.audioMode === "worklet" &&
            machine.audioNode &&
            machine.audioNode.port
          ) {
            try {
              machine.audioNode.port.postMessage({ type: "clear" });
            } catch {
              // ignore
            }
          }
          machine.audioQueuedSamples = 0;
          machine.audioWorkletMaxQueuedSamples = 0;
          machine.audioFillLevelSmoothed = -1;
          if (machine.audioState && pokeyAudioSetFillLevelHint)
            {pokeyAudioSetFillLevelHint(machine.audioState, -1);}
          if (machine.audioNode) machine.audioNode.disconnect();
          machine.audioNode = null;
          machine.audioCtx.close();
        } catch {
          // ignore
        }
        machine.audioMode = "none";
        machine.audioCtx = null;
        machine.audioState = null;
        machine.audioTurbo = false;
        machine.ctx.ioData.pokeyAudio = null;
      }

      function isSioActive(io) {
        if (!io) return false;
        if ((io.sioOutIndex | 0) !== 0) return true;
        if (io.sioDataPhase) return true;
        if ((io.sioInSize | 0) > 0) return true;
        if (io.serialOutputNeedDataCycle !== CYCLE_NEVER) return true;
        if (io.serialOutputTransmissionDoneCycle !== CYCLE_NEVER) return true;
        if (io.serialInputDataReadyCycle !== CYCLE_NEVER) return true;
        return false;
      }

      function syncAudioTurboMode(nextTurbo) {
        if (!machine.audioState) return;
        const next = !!nextTurbo;
        if (next === machine.audioTurbo) return;
        pokeyAudioSync(machine.ctx, machine.ctx.cycleCounter);
        pokeyAudioSetTurbo(machine.audioState, next);
        machine.audioTurbo = next;
      }

      return {
        ensureAudio: ensureAudio,
        stopAudio: stopAudio,
        isSioActive: isSioActive,
        syncAudioTurboMode: syncAudioTurboMode,
      };
    }

    return {
      createRuntime: createRuntime,
    };
  }

  window.A8EAudioRuntime = {
    createApi: createApi,
  };
})();
