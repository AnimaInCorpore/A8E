(function () {
  "use strict";

  const Util = window.A8EUtil;
  let currentApp = null;

  function parseBooleanLike(value) {
    if (value === true || value === false) return value;
    if (value === undefined || value === null) return null;
    const text = String(value).trim().toLowerCase();
    if (
      text === "1" ||
      text === "true" ||
      text === "yes" ||
      text === "on"
    ) {
      return true;
    }
    if (
      text === "0" ||
      text === "false" ||
      text === "no" ||
      text === "off"
    ) {
      return false;
    }
    return null;
  }

  function resolveWorkerPreference() {
    const boot =
      window.A8E_BOOT_OPTIONS && typeof window.A8E_BOOT_OPTIONS === "object"
        ? window.A8E_BOOT_OPTIONS
        : null;
    if (boot) {
      const noWorker = parseBooleanLike(boot.noWorker);
      if (noWorker === true) return false;
      const worker = parseBooleanLike(boot.worker);
      if (worker !== null) return worker;
    }
    if (
      window.location &&
      typeof window.location.search === "string" &&
      typeof window.URLSearchParams === "function"
    ) {
      try {
        const params = new window.URLSearchParams(window.location.search);
        const noWorker = parseBooleanLike(
          params.get("a8e_no_worker") || params.get("noWorker"),
        );
        if (noWorker === true) return false;
        const worker = parseBooleanLike(
          params.get("a8e_worker") || params.get("worker"),
        );
        if (worker !== null) return worker;
      } catch {
        // ignore malformed URLs
      }
    }
    return null;
  }

  function withWorkerPreference(base, workerPreference) {
    if (workerPreference === null) return Object.assign({}, base);
    return Object.assign({}, base, {
      worker: workerPreference,
      noWorker: workerPreference === false,
    });
  }

  // Icons live in icons.svg. Swapping the reference keeps the button's DOM
  // intact, so a click that is in progress is not lost.
  function iconMarkup(name) {
    return '<svg class="icon" aria-hidden="true"><use href="icons.svg#' + name + '"></use></svg>';
  }

  function setIcon(el, name) {
    const use = el.querySelector("use");
    const href = "icons.svg#" + name;
    if (use.getAttribute("href") !== href) use.setAttribute("href", href);
  }

  // Toggle buttons carry their state in the "active" class; settings expose it
  // as aria-pressed, buttons that open a panel as aria-expanded.
  function setToggle(btn, active) {
    btn.classList.toggle("active", active);
    btn.setAttribute(
      btn.hasAttribute("aria-expanded") ? "aria-expanded" : "aria-pressed",
      active ? "true" : "false",
    );
  }

  async function boot() {
    let canvas = document.getElementById("screen");
    const debugEl = document.getElementById("debug");
    canvas.tabIndex = 0;
    const nativeScreenW = canvas.width | 0;
    const nativeScreenH = canvas.height | 0;
    const screenViewport = canvas.parentElement;
    const screenPanel = screenViewport.parentElement;
    const topbar = document.querySelector(".topbar");
    const keyboardPanel = document.getElementById("keyboardPanel");
    const joystickPanel = document.getElementById("joystickPanel");
    let app = null;
    const workerPreference = resolveWorkerPreference();
    const useWorkerApp =
      window.A8EApp &&
      ((typeof window.A8EApp.shouldUseWorker === "function" &&
        window.A8EApp.shouldUseWorker({
          worker: workerPreference,
          noWorker: workerPreference === false,
        })) ||
        (typeof window.A8EApp.supportsWorker === "function" &&
          workerPreference !== false &&
          window.A8EApp.supportsWorker()));
    let gl = null;
    if (!useWorkerApp) {
      try {
        gl =
          canvas.getContext("webgl2", {
            alpha: true,
            antialias: false,
            depth: false,
            stencil: false,
            premultipliedAlpha: false,
            preserveDrawingBuffer: false,
            powerPreference: "high-performance",
          }) ||
          canvas.getContext("webgl", {
            alpha: true,
            antialias: false,
            depth: false,
            stencil: false,
            premultipliedAlpha: false,
            preserveDrawingBuffer: false,
            powerPreference: "high-performance",
          }) ||
          canvas.getContext("experimental-webgl", {
            alpha: true,
            antialias: false,
            depth: false,
            stencil: false,
            premultipliedAlpha: false,
            preserveDrawingBuffer: false,
          });
      } catch {
        gl = null;
      }
    }

    let ctx2d = null;
    let crtCanvas = null;
    let onLayoutResize = null;
    let onCrtContextLost = null;
    let onCrtContextRestored = null;
    let onFullscreenChange = null;
    let didCleanup = false;
    let workerRenderWidth = 0;
    let workerRenderHeight = 0;
    let pendingRunPauseAction = null;
    let runPauseRequestToken = 0;

    function fitDisplayWidth(maxW, maxH) {
      return Math.floor(Math.min(maxW, (maxH * nativeScreenW) / nativeScreenH));
    }

    // Fits the display into the window above the on-screen keyboard, with the
    // joystick beside or below it, whichever leaves the larger picture. In a
    // window too low for that the display keeps its native height and the page
    // scrolls.
    function resizeDisplayCanvas() {
      document.documentElement.style.setProperty(
        "--topbar-h",
        topbar.offsetHeight + "px",
      );
      let cssW;
      if (isViewportFullscreen()) {
        cssW = fitDisplayWidth(
          screenViewport.clientWidth,
          screenViewport.clientHeight,
        );
      } else {
        const layoutStyle = window.getComputedStyle(screenPanel.parentElement);
        const gap = parseFloat(layoutStyle.rowGap) || 0;
        const maxW = screenPanel.clientWidth;
        let maxH =
          document.documentElement.clientHeight -
          topbar.offsetHeight -
          parseFloat(layoutStyle.paddingTop) -
          parseFloat(layoutStyle.paddingBottom);
        if (!keyboardPanel.hidden) maxH -= keyboardPanel.offsetHeight + gap;
        cssW = fitDisplayWidth(maxW, Math.max(maxH, nativeScreenH));
        if (!joystickPanel.hidden) {
          const beside = fitDisplayWidth(
            maxW - joystickPanel.offsetWidth - gap,
            Math.max(maxH, nativeScreenH),
          );
          const below = fitDisplayWidth(
            maxW,
            Math.max(maxH - joystickPanel.offsetHeight - gap, nativeScreenH),
          );
          screenPanel.classList.toggle("joystick-beside", beside >= below);
          cssW = Math.max(beside, below);
        }
      }

      canvas.style.width = cssW + "px";
      canvas.style.height =
        Math.round((cssW * nativeScreenH) / nativeScreenW) + "px";
    }

    function resizeCrtCanvas() {
      resizeDisplayCanvas();
      if (!gl && !useWorkerApp) return;
      const dpr = window.devicePixelRatio || 1;
      const rect = canvas.getBoundingClientRect();
      const cssW = Math.max(1, Math.round(rect.width || nativeScreenW));
      const cssH = Math.max(1, Math.round(rect.height || nativeScreenH));
      const targetW = Math.max(nativeScreenW, Math.round(cssW * dpr));
      const targetH = Math.max(nativeScreenH, Math.round(cssH * dpr));
      if (useWorkerApp) {
        if (
          app &&
          typeof app.setRenderSize === "function" &&
          (workerRenderWidth !== targetW || workerRenderHeight !== targetH)
        ) {
          workerRenderWidth = targetW;
          workerRenderHeight = targetH;
          app.setRenderSize(targetW, targetH);
        }
        return;
      }
      if (canvas.width !== targetW || canvas.height !== targetH) {
        canvas.width = targetW;
        canvas.height = targetH;
        if (app && typeof app.setRenderSize === "function")
          {app.setRenderSize(targetW, targetH);}
      }
    }

    function detachLayoutHooks() {
      if (!onLayoutResize) return;
      window.removeEventListener("resize", onLayoutResize);
      if (window.visualViewport)
        {window.visualViewport.removeEventListener("resize", onLayoutResize);}
      onLayoutResize = null;
    }

    function detachCrtHooks() {
      if (!crtCanvas) return;
      if (onCrtContextLost)
        {crtCanvas.removeEventListener(
          "webglcontextlost",
          onCrtContextLost,
          false,
        );}
      if (onCrtContextRestored)
        {crtCanvas.removeEventListener(
          "webglcontextrestored",
          onCrtContextRestored,
          false,
        );}
      crtCanvas = null;
      onCrtContextLost = null;
      onCrtContextRestored = null;
    }

    function isMobile() {
      return (
        window.innerWidth <= 980 ||
        (window.matchMedia && window.matchMedia("(max-width: 980px)").matches)
      );
    }

    function cleanup() {
      if (didCleanup) return;
      didCleanup = true;
      detachLayoutHooks();
      detachCrtHooks();
      if (onFullscreenChange) {
        document.removeEventListener("fullscreenchange", onFullscreenChange);
        document.removeEventListener(
          "webkitfullscreenchange",
          onFullscreenChange,
        );
      }
      if (app && app.dispose) app.dispose();
      currentApp = null;
      if (
        window.A8EAutomation &&
        typeof window.A8EAutomation.detach === "function"
      ) {
        window.A8EAutomation.detach();
      }
    }

    if (useWorkerApp) {
      canvas.classList.add("crtEnabled");
    } else if (gl) {
      canvas.classList.add("crtEnabled");
      resizeCrtCanvas();

      crtCanvas = canvas;
      onCrtContextLost = function (e) {
        e.preventDefault();
        if (app && app.pause) {
          app.pause();
          setButtons(false);
        }
        gl = null;
      };
      onCrtContextRestored = function () {
        window.setTimeout(function () {
          window.location.reload();
        }, 0);
      };

      crtCanvas.addEventListener("webglcontextlost", onCrtContextLost, false);
      crtCanvas.addEventListener(
        "webglcontextrestored",
        onCrtContextRestored,
        false,
      );
    } else {
      canvas.classList.remove("crtEnabled");
      ctx2d = canvas.getContext("2d", { alpha: false });
    }

    onLayoutResize = resizeCrtCanvas;
    window.addEventListener("resize", onLayoutResize);
    if (window.visualViewport)
      {window.visualViewport.addEventListener("resize", onLayoutResize);}
    requestAnimationFrame(onLayoutResize);

    const btnStart = document.getElementById("btnStart");
    const btnReset = document.getElementById("btnReset");
    const btnControlsCollapse = document.getElementById("btnControlsCollapse");
    const btnFullscreen = document.getElementById("btnFullscreen");
    const btnAppFullscreen = document.getElementById("btnAppFullscreen");
    const btnTurbo = document.getElementById("btnTurbo");
    const btnSioTurbo = document.getElementById("btnSioTurbo");
    const btnAudio = document.getElementById("btnAudio");
    const btnJoystick = document.getElementById("btnJoystick");
    const btnKeyboard = document.getElementById("btnKeyboard");
    const btnKeyboardMap = document.getElementById("btnKeyboardMap");
    const btnOptionOnStart = document.getElementById("btnOptionOnStart");
    const btnHostFs = document.getElementById("btnHostFs");
    const btnAssembler = document.getElementById("btnAssembler");
    const btnSnapshots = document.getElementById("btnSnapshots");
    const videoStandardSelect = document.getElementById("videoStandardSelect");
    const memoryExpansionSelect = document.getElementById("memoryExpansionSelect");
    if (memoryExpansionSelect) {
      try {
        const stored = window.localStorage.getItem("jsA8E.memoryExpansion");
        if (stored) memoryExpansionSelect.value = stored;
      } catch {
        // storage may be unavailable
      }
      if (!memoryExpansionSelect.value) memoryExpansionSelect.value = "none";
    }
    const secondaryControls = document.getElementById("secondaryControls");

    function getKeyboardMappingModeFromUi() {
      if (!btnKeyboardMap) return "translated";
      return btnKeyboardMap.classList.contains("active")
        ? "translated"
        : "original";
    }

    const romOs = document.getElementById("romOs");
    const romBasic = document.getElementById("romBasic");
    const disk1 = document.getElementById("disk1");
    const romOsStatus = document.getElementById("romOsStatus");
    const romBasicStatus = document.getElementById("romBasicStatus");
    const diskStatus = document.getElementById("diskStatus");
    const atariKeyboard = document.getElementById("atariKeyboard");
    const joystickArea = document.getElementById("joystickArea");
    const fireButton = document.getElementById("fireButton");
    const joystickGlows = {
      up: document.getElementById("glowUp"),
      down: document.getElementById("glowDown"),
      left: document.getElementById("glowLeft"),
      right: document.getElementById("glowRight"),
    };
    const virtualModifiers = {
      ctrl: false,
      shift: false,
    };
    const physicalModifierKeys = {
      ctrl: new Set(),
      shift: new Set(),
    };
    let emulatedShiftDown = false;
    const pressedVirtualKeysByPointer = new Map();
    const pressedPhysicalKeysByToken = new Map();
    const keyboardButtonsByCode = new Map();
    const keyboardButtonsByKey = new Map();
    const keyboardModifierButtons = {
      ctrl: [],
      shift: [],
    };
    const pressedButtonRefCount = new WeakMap();
    const pressedButtonsBySource = new Map();
    let flashTokenCounter = 0;
    let virtualTapTokenCounter = 0;
    const joystickState = {
      up: false,
      down: false,
      left: false,
      right: false,
      fire: false,
    };
    let stickPointerId = null;
    let firePointerId = null;
    // Joystick geometry in units of the SVG viewBox (320 x 320).
    const JOYSTICK_ART_WIDTH = 320;
    const JOYSTICK_GRIP_X = 160;
    const JOYSTICK_GRIP_Y = 164;
    const JOYSTICK_MAX_TILT = 42;
    const JOYSTICK_DEAD_ZONE = 9;
    // Eight equal sectors: a direction counts from sin(22.5 deg) on.
    const JOYSTICK_SECTOR = 0.3827;
    const JOYSTICK_DIRECTION_UP = {
      name: "up",
      key: "ArrowUp",
      code: "ArrowUp",
      sdlSym: 273,
    };
    const JOYSTICK_DIRECTION_DOWN = {
      name: "down",
      key: "ArrowDown",
      code: "ArrowDown",
      sdlSym: 274,
    };
    const JOYSTICK_DIRECTION_LEFT = {
      name: "left",
      key: "ArrowLeft",
      code: "ArrowLeft",
      sdlSym: 276,
    };
    const JOYSTICK_DIRECTION_RIGHT = {
      name: "right",
      key: "ArrowRight",
      code: "ArrowRight",
      sdlSym: 275,
    };

    if (
      !useWorkerApp &&
      gl &&
      window.A8EGlRenderer &&
      window.A8EGlRenderer.loadShaderSources
    ) {
      try {
        await window.A8EGlRenderer.loadShaderSources();
      } catch {
        // create() will fail and trigger the existing 2D fallback path below.
      }
    }

    if (useWorkerApp) {
      app = window.A8EApp.create(withWorkerPreference({
        canvas: canvas,
        gl: null,
        ctx2d: null,
        debugEl: debugEl,
        audioEnabled: btnAudio.classList.contains("active"),
        turbo: btnTurbo.classList.contains("active"),
        sioTurbo: btnSioTurbo.classList.contains("active"),
        optionOnStart: btnOptionOnStart.classList.contains("active"),
        memoryExpansion: memoryExpansionSelect ? memoryExpansionSelect.value : "none",
        keyboardMappingMode: getKeyboardMappingModeFromUi(),
      }, workerPreference));
      resizeCrtCanvas();
    } else {
      try {
        app = window.A8EApp.create(withWorkerPreference({
          canvas: canvas,
          gl: gl,
          ctx2d: ctx2d,
          debugEl: debugEl,
          audioEnabled: btnAudio.classList.contains("active"),
          turbo: btnTurbo.classList.contains("active"),
          sioTurbo: btnSioTurbo.classList.contains("active"),
          optionOnStart: btnOptionOnStart.classList.contains("active"),
          memoryExpansion: memoryExpansionSelect ? memoryExpansionSelect.value : "none",
          keyboardMappingMode: getKeyboardMappingModeFromUi(),
        }, workerPreference));
      } catch (e) {
        // If WebGL init succeeded but shader/program setup failed, fall back to 2D by replacing the canvas.
        if (gl && !ctx2d) {
          detachCrtHooks();
          const parent = canvas.parentNode;
          if (parent) {
            const nextCanvas = canvas.cloneNode(false);
            nextCanvas.width = nativeScreenW;
            nextCanvas.height = nativeScreenH;
            nextCanvas.classList.remove("crtEnabled");
            parent.replaceChild(nextCanvas, canvas);
            canvas = nextCanvas;
            canvas.tabIndex = 0;
            gl = null;
            ctx2d = canvas.getContext("2d", { alpha: false });
            app = window.A8EApp.create(withWorkerPreference({
              canvas: canvas,
              gl: null,
              ctx2d: ctx2d,
              debugEl: debugEl,
              audioEnabled: btnAudio.classList.contains("active"),
              turbo: btnTurbo.classList.contains("active"),
              sioTurbo: btnSioTurbo.classList.contains("active"),
              optionOnStart: btnOptionOnStart.classList.contains("active"),
              memoryExpansion: memoryExpansionSelect ? memoryExpansionSelect.value : "none",
              keyboardMappingMode: getKeyboardMappingModeFromUi(),
            }, workerPreference));
            resizeCrtCanvas();
          } else {
            throw e;
          }
        } else {
          throw e;
        }
      }
    }

    window.addEventListener("beforeunload", cleanup);

    function setRunPauseButton(running, pendingAction) {
      setIcon(btnStart, running ? "pause" : "play");
      keyboardPanel.classList.toggle("powered", running);
      const label = pendingAction === "pause"
        ? "Pausing emulation..."
        : pendingAction === "start"
          ? "Starting emulation..."
          : running
            ? "Pause emulation. Use this button again to continue from the current state."
            : "Start emulation and run the loaded Atari system.";
      btnStart.title = label;
      btnStart.setAttribute(
        "aria-label",
        label,
      );
      btnStart.setAttribute(
        "aria-busy",
        pendingAction ? "true" : "false",
      );
    }

    function setSecondaryControlsExpanded(expanded, skipLayoutRefresh) {
      if (!secondaryControls || !btnControlsCollapse) return;
      const isExpanded = !!expanded;
      secondaryControls.hidden = !isExpanded;
      setIcon(btnControlsCollapse, isExpanded ? "chevron-up" : "chevron-down");
      btnControlsCollapse.title = isExpanded
        ? "Collapse the secondary toolbar controls."
        : "Expand the secondary toolbar controls.";
      btnControlsCollapse.setAttribute(
        "aria-expanded",
        isExpanded ? "true" : "false",
      );
      if (skipLayoutRefresh) return;
      resizeCrtCanvas();
    }

    function getRunPauseDisplayState(running) {
      if (pendingRunPauseAction === "start") return true;
      if (pendingRunPauseAction === "pause") return false;
      return !!running;
    }

    function setButtons(running) {
      const busy = !!pendingRunPauseAction;
      setRunPauseButton(getRunPauseDisplayState(running), pendingRunPauseAction);
      btnStart.disabled = !app.isReady() || busy;
      btnReset.disabled = !app.isReady() || busy;
    }

    if (app && typeof app.onDebugStateChange === "function") {
      // Fires every frame, more often than the buttons need an update.
      let statusTimer = 0;
      app.onDebugStateChange(function () {
        if (statusTimer) return;
        statusTimer = window.setTimeout(function () {
          statusTimer = 0;
          updateStatus();
        }, 100);
      });
    }

    function focusCanvas(preventScroll) {
      if (!canvas || typeof canvas.focus !== "function") return;
      if (!preventScroll) canvas.scrollIntoView({ block: "nearest" });
      canvas.focus({ preventScroll: true });
    }

    function getFullscreenElement() {
      return (
        document.fullscreenElement || document.webkitFullscreenElement || null
      );
    }

    function isViewportFullscreen() {
      return getFullscreenElement() === screenViewport;
    }

    function isAppFullscreen() {
      return getFullscreenElement() === document.documentElement;
    }

    function updateFullscreenButton() {
      const active = isViewportFullscreen();
      const label = active
        ? "Exit fullscreen mode and return to the normal emulator layout."
        : "Enter fullscreen mode for the emulator display area.";
      setIcon(btnFullscreen, active ? "compress" : "expand");
      btnFullscreen.title = label;
      btnFullscreen.setAttribute("aria-label", label);
    }

    function updateAppFullscreenButton() {
      const active = isAppFullscreen();
      const label = active
        ? "Exit fullscreen mode for the complete emulator workspace."
        : "Enter fullscreen mode for the complete emulator workspace.";
      setIcon(btnAppFullscreen, active ? "compress" : "workspace");
      btnAppFullscreen.title = label;
      btnAppFullscreen.setAttribute("aria-label", label);
    }

    function removeFullscreenHint() {
      const hint = screenViewport.querySelector(".fullscreen-hint");
      if (hint) hint.remove();
    }

    function showFullscreenHint() {
      removeFullscreenHint();
      const hint = document.createElement("div");
      hint.className = "fullscreen-hint";
      hint.textContent = "Press Escape or F11 to exit fullscreen";
      screenViewport.appendChild(hint);
      setTimeout(function () {
        hint.classList.add("fade");
        setTimeout(function () {
          hint.remove();
        }, 500);
      }, 2500);
    }

    // Enters fullscreen for el, leaving the other fullscreen mode first.
    function enterFullscreen(el) {
      if (!getFullscreenElement()) return requestFullscreen(el);
      return Promise.resolve(exitFullscreen()).then(function () {
        return requestFullscreen(el);
      });
    }

    function toggleFullscreen() {
      const op = isViewportFullscreen()
        ? exitFullscreen()
        : enterFullscreen(screenViewport);
      Promise.resolve(op)
        .then(function () {
          updateFullscreenButton();
          updateAppFullscreenButton();
          resizeCrtCanvas();
          focusCanvas(false);
        })
        .catch(function () {
          // Fullscreen error - silently ignore
        });
    }

    function addButtonLookupEntry(map, key, button) {
      if (!key || !button) return;
      let list = map.get(key);
      if (!list) {
        list = [];
        map.set(key, list);
      }
      list.push(button);
    }

    function normalizeKeyboardDataKey(key) {
      if (key === null || key === undefined) return "";
      const v = String(key);
      if (v === "Spacebar" || v === "Space") return " ";
      if (v.length === 1) return v.toLowerCase();
      return v;
    }

    function indexKeyboardButtons() {
      keyboardButtonsByCode.clear();
      keyboardButtonsByKey.clear();
      keyboardModifierButtons.ctrl.length = 0;
      keyboardModifierButtons.shift.length = 0;
      if (!atariKeyboard) return;
      const buttons = atariKeyboard.querySelectorAll("button.kbKey");
      buttons.forEach(function (button) {
        addButtonLookupEntry(
          keyboardButtonsByCode,
          button.getAttribute("data-code") || "",
          button,
        );
        addButtonLookupEntry(
          keyboardButtonsByKey,
          normalizeKeyboardDataKey(button.getAttribute("data-key")),
          button,
        );
        const modifier = button.getAttribute("data-modifier");
        if (modifier === "shift" || modifier === "ctrl") {
          keyboardModifierButtons[modifier].push(button);
        }
      });
    }

    function setButtonPressed(button, sourceToken, isDown) {
      if (!button || !sourceToken) return;
      const source = String(sourceToken);
      let sourceButtons = pressedButtonsBySource.get(source);
      if (isDown) {
        if (!sourceButtons) {
          sourceButtons = new Set();
          pressedButtonsBySource.set(source, sourceButtons);
        }
        if (sourceButtons.has(button)) return;
        sourceButtons.add(button);
        const nextCount = (pressedButtonRefCount.get(button) || 0) + 1;
        pressedButtonRefCount.set(button, nextCount);
        if (nextCount === 1) button.classList.add("pressed");
        return;
      }
      if (!sourceButtons || !sourceButtons.has(button)) return;
      sourceButtons.delete(button);
      if (sourceButtons.size === 0) pressedButtonsBySource.delete(source);
      const next = (pressedButtonRefCount.get(button) || 0) - 1;
      if (next <= 0) {
        pressedButtonRefCount.delete(button);
        button.classList.remove("pressed");
      } else {
        pressedButtonRefCount.set(button, next);
      }
    }

    function setButtonsPressed(buttons, sourceToken, isDown) {
      if (!buttons || !buttons.length) return;
      buttons.forEach(function (button) {
        setButtonPressed(button, sourceToken, isDown);
      });
    }

    function clearButtonPressSource(sourceToken) {
      if (!sourceToken) return;
      const source = String(sourceToken);
      const sourceButtons = pressedButtonsBySource.get(source);
      if (!sourceButtons || sourceButtons.size === 0) {
        pressedButtonsBySource.delete(source);
        return;
      }
      Array.from(sourceButtons).forEach(function (button) {
        setButtonPressed(button, source, false);
      });
    }

    function physicalKeyToken(e) {
      if (e && e.code) return e.code;
      const key = normalizeKeyboardDataKey((e && e.key) || "Unknown");
      const location = e && typeof e.location === "number" ? e.location : 0;
      return key + ":" + location;
    }

    function findButtonsForPhysicalEvent(e) {
      if (!atariKeyboard) return [];
      const modifier = modifierForPhysicalEvent(e);
      if (modifier === "shift" || modifier === "ctrl") return [];
      const code = (e && e.code) || "";
      if (code && keyboardButtonsByCode.has(code))
        {return keyboardButtonsByCode.get(code);}
      const key = normalizeKeyboardDataKey((e && e.key) || "");
      if (key && keyboardButtonsByKey.has(key))
        {return keyboardButtonsByKey.get(key);}
      return [];
    }

    function syncPhysicalKeyVisual(e, isDown) {
      const token = physicalKeyToken(e);
      const sourceToken = "physbtn:" + token;
      if (isDown) {
        if (pressedPhysicalKeysByToken.has(token)) return;
        const buttons = findButtonsForPhysicalEvent(e);
        if (!buttons.length) return;
        pressedPhysicalKeysByToken.set(token, buttons);
        setButtonsPressed(buttons, sourceToken, true);
        return;
      }
      if (!pressedPhysicalKeysByToken.has(token)) return;
      const prevButtons = pressedPhysicalKeysByToken.get(token) || [];
      pressedPhysicalKeysByToken.delete(token);
      setButtonsPressed(prevButtons, sourceToken, false);
    }

    function clearPhysicalKeyVisuals() {
      Array.from(pressedPhysicalKeysByToken.keys()).forEach(function (token) {
        const buttons = pressedPhysicalKeysByToken.get(token) || [];
        pressedPhysicalKeysByToken.delete(token);
        setButtonsPressed(buttons, "physbtn:" + token, false);
      });
    }

    function setModifierButtons(modifier, active) {
      if (!atariKeyboard) return;
      const buttons = keyboardModifierButtons[modifier] || [];
      buttons.forEach(function (button) {
        setToggle(button, active);
      });
    }

    function isModifierActive(modifier) {
      const heldPhysical =
        physicalModifierKeys[modifier] &&
        physicalModifierKeys[modifier].size > 0;
      return !!virtualModifiers[modifier] || heldPhysical;
    }

    function refreshModifierButtons(modifier) {
      setModifierButtons(modifier, isModifierActive(modifier));
    }

    function modifierForPhysicalEvent(e) {
      const key = (e && e.key) || "";
      const code = (e && e.code) || "";
      if (key === "Shift" || code === "ShiftLeft" || code === "ShiftRight")
        {return "shift";}
      if (
        key === "Control" ||
        code === "ControlLeft" ||
        code === "ControlRight"
      )
        {return "ctrl";}
      return null;
    }

    function physicalModifierToken(e) {
      if (e && e.code) return e.code;
      const key = (e && e.key) || "Modifier";
      const location = e && typeof e.location === "number" ? e.location : 0;
      return key + ":" + location;
    }

    function trackPhysicalModifier(e, isDown) {
      const modifier = modifierForPhysicalEvent(e);
      if (!modifier) return;
      const keySet = physicalModifierKeys[modifier];
      const token = physicalModifierToken(e);
      if (isDown) keySet.add(token);
      else keySet.delete(token);
      refreshModifierButtons(modifier);
      if (modifier === "shift") syncShiftStateToEmulator();
    }

    function clearPhysicalModifiers() {
      const hadShift = physicalModifierKeys.shift.size > 0;
      const hadCtrl = physicalModifierKeys.ctrl.size > 0;
      physicalModifierKeys.shift.clear();
      physicalModifierKeys.ctrl.clear();
      if (hadShift) refreshModifierButtons("shift");
      if (hadCtrl) refreshModifierButtons("ctrl");
      if (hadShift) syncShiftStateToEmulator();
    }

    function normalizePhysicalKeyEvent(e, isDown) {
      trackPhysicalModifier(e, isDown);
      if (modifierForPhysicalEvent(e) === "shift") return null;
      const virtualCtrlActive = !!virtualModifiers.ctrl;
      const virtualShiftActive = !!virtualModifiers.shift;
      return {
        key: e.key,
        code: e.code || "",
        altGraph: !!(
          e &&
          typeof e.getModifierState === "function" &&
          e.getModifierState("AltGraph")
        ),
        ctrlKey: !!e.ctrlKey || isModifierActive("ctrl"),
        shiftKey: !!e.shiftKey || isModifierActive("shift"),
        virtualCtrlKey: virtualCtrlActive,
        virtualShiftKey: virtualShiftActive,
        sourceToken: "phys:" + physicalKeyToken(e),
      };
    }

    function shouldTrackGlobalModifierEvent() {
      const active = document.activeElement;
      if (active === canvas) return true;
      if (atariKeyboard && active && atariKeyboard.contains(active))
        {return true;}
      return false;
    }

    function setCtrlModifier(active) {
      const next = !!active;
      if (virtualModifiers.ctrl === next) return;
      virtualModifiers.ctrl = next;
      refreshModifierButtons("ctrl");
    }

    function makeVirtualKeyEvent(
      key,
      code,
      shiftOverride,
      sdlSym,
      sourceToken,
    ) {
      const ev = {
        key: key,
        code: code || "",
        // Virtual key presses should be deterministic and only depend on
        // virtual modifier toggles, not currently held physical modifiers.
        ctrlKey: !!virtualModifiers.ctrl,
        shiftKey:
          shiftOverride !== undefined
            ? !!shiftOverride
            : !!virtualModifiers.shift,
      };
      if (typeof sdlSym === "number" && isFinite(sdlSym))
        {ev.sdlSym = sdlSym | 0;}
      if (sourceToken !== undefined && sourceToken !== null)
        {ev.sourceToken = String(sourceToken);}
      return ev;
    }

    function syncShiftStateToEmulator() {
      if (!app || !app.onKeyDown || !app.onKeyUp) return;
      const next = isModifierActive("shift");
      if (next === emulatedShiftDown) return;
      emulatedShiftDown = next;
      const ev = makeVirtualKeyEvent(
        "Shift",
        "ShiftLeft",
        next,
        undefined,
        "modifier:shift",
      );
      if (next) app.onKeyDown(ev);
      else app.onKeyUp(ev);
    }

    function setShiftModifier(active) {
      const next = !!active;
      if (virtualModifiers.shift === next) return;
      virtualModifiers.shift = next;
      refreshModifierButtons("shift");
      syncShiftStateToEmulator();
    }

    function flashVirtualKey(btn, durationMs) {
      if (!btn) return;
      const sourceToken = "flash:" + ++flashTokenCounter;
      setButtonPressed(btn, sourceToken, true);
      window.setTimeout(function () {
        setButtonPressed(btn, sourceToken, false);
      }, durationMs || 120);
    }

    function pressVirtualKey(key, code, sdlSym) {
      if (!app || !app.onKeyDown || !app.onKeyUp) return;
      const ev = makeVirtualKeyEvent(
        key,
        code,
        undefined,
        sdlSym,
        "vktap:" + ++virtualTapTokenCounter,
      );
      app.onKeyDown(ev);
      app.onKeyUp(ev);
      if (virtualModifiers.shift) setShiftModifier(false);
      if (virtualModifiers.ctrl) setCtrlModifier(false);
    }

    function parseSdlSym(btn) {
      if (!btn) return null;
      const sdl = btn.getAttribute("data-sdl");
      if (!sdl) return null;
      const parsed = parseInt(sdl, 10);
      return isFinite(parsed) ? parsed : null;
    }

    function releasePointerVirtualKey(pointerId) {
      if (!pressedVirtualKeysByPointer.has(pointerId)) return;
      const st = pressedVirtualKeysByPointer.get(pointerId);
      pressedVirtualKeysByPointer.delete(pointerId);
      clearButtonPressSource(st.sourceToken);
      if (app && app.onKeyUp) {
        app.onKeyUp(
          makeVirtualKeyEvent(
            st.key,
            st.code,
            undefined,
            st.sdlSym,
            st.sourceToken,
          ),
        );
      }
      if (st.consumeShift && virtualModifiers.shift) setShiftModifier(false);
      if (st.consumeCtrl && virtualModifiers.ctrl) setCtrlModifier(false);
    }

    function makeJoystickEvent(key, code, sdlSym, sourceToken) {
      return {
        key: key,
        code: code,
        ctrlKey: false,
        shiftKey: false,
        sdlSym: sdlSym,
        sourceToken: sourceToken,
      };
    }

    function setSingleJoystickDirection(def, nextPressed) {
      if (joystickState[def.name] === nextPressed) return;
      joystickState[def.name] = nextPressed;
      const glow = joystickGlows[def.name];
      if (glow) glow.classList.toggle("active", nextPressed);
      if (!app || !app.onKeyDown || !app.onKeyUp) return;
      const ev = makeJoystickEvent(
        def.key,
        def.code,
        def.sdlSym,
        "joy:" + def.name,
      );
      if (nextPressed) app.onKeyDown(ev);
      else app.onKeyUp(ev);
    }

    function setJoystickDirection(up, down, left, right) {
      setSingleJoystickDirection(JOYSTICK_DIRECTION_UP, !!up);
      setSingleJoystickDirection(JOYSTICK_DIRECTION_DOWN, !!down);
      setSingleJoystickDirection(JOYSTICK_DIRECTION_LEFT, !!left);
      setSingleJoystickDirection(JOYSTICK_DIRECTION_RIGHT, !!right);
    }

    function setJoystickFire(active) {
      const next = !!active;
      if (joystickState.fire === next) return;
      joystickState.fire = next;
      if (fireButton) fireButton.classList.toggle("active", next);
      if (!app || !app.onKeyDown || !app.onKeyUp) return;
      const ev = makeJoystickEvent("Alt", "AltLeft", 308, "joy:fire");
      if (next) app.onKeyDown(ev);
      else app.onKeyUp(ev);
    }

    function resetJoystickStick() {
      joystickArea.classList.remove("grabbing");
      joystickArea.style.removeProperty("--tilt-x");
      joystickArea.style.removeProperty("--tilt-y");
      setJoystickDirection(false, false, false, false);
    }

    function processJoystickMove(clientX, clientY) {
      const rect = joystickArea.getBoundingClientRect();
      const scale = rect.width / JOYSTICK_ART_WIDTH;
      const dx = (clientX - rect.left) / scale - JOYSTICK_GRIP_X;
      const dy = (clientY - rect.top) / scale - JOYSTICK_GRIP_Y;
      const distance = Math.hypot(dx, dy);
      const tilt = distance > JOYSTICK_MAX_TILT ? JOYSTICK_MAX_TILT / distance : 1;
      joystickArea.style.setProperty("--tilt-x", (dx * tilt).toFixed(1));
      joystickArea.style.setProperty("--tilt-y", (dy * tilt).toFixed(1));

      const threshold =
        distance > JOYSTICK_DEAD_ZONE ? distance * JOYSTICK_SECTOR : Infinity;
      setJoystickDirection(
        dy < -threshold,
        dy > threshold,
        dx < -threshold,
        dx > threshold,
      );
    }

    function handleJoystickPointerMove(e) {
      if (e.pointerId !== stickPointerId) return;
      processJoystickMove(e.clientX, e.clientY);
      e.preventDefault();
    }

    function resetJoystickControls() {
      stickPointerId = null;
      firePointerId = null;
      resetJoystickStick();
      setJoystickFire(false);
    }

    function endJoystickPointer(pointerId) {
      let changed = false;
      if (pointerId === stickPointerId) {
        stickPointerId = null;
        resetJoystickStick();
        changed = true;
      }
      if (pointerId === firePointerId) {
        firePointerId = null;
        setJoystickFire(false);
        changed = true;
      }
      return changed;
    }

    function setJoystickEnabled(active) {
      if (!btnJoystick || !joystickPanel) return;
      const enabled = !!active;
      setToggle(btnJoystick, enabled);
      joystickPanel.hidden = !enabled;
      btnJoystick.title = enabled
        ? "Hide the on-screen joystick controls."
        : "Show the on-screen joystick controls.";

      if (!enabled) resetJoystickControls();
      resizeCrtCanvas();
      focusCanvas(true);
    }

    function resetKeyboardControls() {
      if (pressedVirtualKeysByPointer.size > 0) {
        Array.from(pressedVirtualKeysByPointer.keys()).forEach(
          function (pointerId) {
            releasePointerVirtualKey(pointerId);
          },
        );
      }
      if (virtualModifiers.shift) setShiftModifier(false);
      if (virtualModifiers.ctrl) setCtrlModifier(false);
    }

    function setKeyboardEnabled(active) {
      if (!btnKeyboard || !keyboardPanel) return;
      const enabled = !!active;
      setToggle(btnKeyboard, enabled);
      keyboardPanel.hidden = !enabled;
      btnKeyboard.title = enabled
        ? "Hide the on-screen keyboard controls."
        : "Show the on-screen keyboard controls.";

      if (!enabled) resetKeyboardControls();
      resizeCrtCanvas();
      focusCanvas(true);
    }

    function setKeyboardMappingMode(mode, applyToApp) {
      const normalizedMode = mode === "original" ? "original" : "translated";
      const translated = normalizedMode === "translated";
      if (btnKeyboardMap) {
        setToggle(btnKeyboardMap, translated);
        btnKeyboardMap.title = translated
          ? "Keyboard mapping: translated symbols for local layouts (recommended for BASIC typing)."
          : "Keyboard mapping: original Atari key positions (US layout style).";
      }
      if (
        applyToApp &&
        app &&
        typeof app.setKeyboardMappingMode === "function"
      ) {
        app.setKeyboardMappingMode(normalizedMode);
      }
    }

    function requestFullscreen(el) {
      if (el.requestFullscreen) return el.requestFullscreen();
      if (el.webkitRequestFullscreen) return el.webkitRequestFullscreen();
      return Promise.reject(
        new Error("Fullscreen is not supported in this browser."),
      );
    }

    function exitFullscreen() {
      if (document.exitFullscreen) return document.exitFullscreen();
      if (document.webkitExitFullscreen) return document.webkitExitFullscreen();
      return Promise.resolve();
    }

    function setLoadedIcon(el, loaded) {
      el.classList.toggle("loaded", loaded);
      el.setAttribute("aria-label", loaded ? "loaded" : "not loaded");
      setIcon(el, loaded ? "loaded" : "not-loaded");
    }

    function updateStatus() {
      setLoadedIcon(romOsStatus, app.hasOsRom());
      setLoadedIcon(romBasicStatus, app.hasBasicRom());
      setLoadedIcon(diskStatus, app.hasMountedDiskForDeviceSlot(0));

      // Reconcile config toggle buttons with the app's current state so that
      // snapshot restore (which writes config internally) keeps the UI in sync.
      if (btnTurbo && typeof app.getTurbo === "function") {
        setToggle(btnTurbo, !!app.getTurbo());
      }
      if (btnSioTurbo && typeof app.getSioTurbo === "function") {
        setToggle(btnSioTurbo, !!app.getSioTurbo());
      }
      if (btnAudio && typeof app.getAudioEnabled === "function") {
        setToggle(btnAudio, !!app.getAudioEnabled());
      }
      if (btnOptionOnStart && typeof app.getOptionOnStart === "function") {
        setToggle(btnOptionOnStart, !!app.getOptionOnStart());
      }
      if (typeof app.getKeyboardMappingMode === "function") {
        setKeyboardMappingMode(app.getKeyboardMappingMode(), false);
      }

      setButtons(app.isRunning());
    }

    function bindToggleButton(btn, onToggle) {
      if (!btn) return;
      btn.addEventListener("click", function (e) {
        const active = !btn.classList.contains("active");
        setToggle(btn, active);
        onToggle(active);
        // Back to the display after a click; keyboard users stay on the button.
        if (e.detail > 0) focusCanvas(true);
      });
    }

    function handleRunPauseRequest(action, runRequest) {
      const requestToken = ++runPauseRequestToken;
      pendingRunPauseAction = action;
      setButtons(app.isRunning());
      let result;
      try {
        result = runRequest();
      } catch (err) {
        pendingRunPauseAction = null;
        setButtons(app.isRunning());
        console.error(
          'Failed to ' + (action === "pause" ? "pause" : "start") + " emulation:",
          err,
        );
        return;
      }
      Promise.resolve(result)
        .catch(function (err) {
          console.error(
            'Failed to ' + (action === "pause" ? "pause" : "start") + " emulation:",
            err,
          );
        })
        .finally(function () {
          if (requestToken !== runPauseRequestToken) return;
          pendingRunPauseAction = null;
          updateStatus();
        });
    }

    btnStart.addEventListener("click", function () {
      if (pendingRunPauseAction) return;
      if (app.isRunning()) {
        handleRunPauseRequest("pause", function () {
          return app.pause();
        });
        return;
      }
      handleRunPauseRequest("start", function () {
        return app.start();
      });
      focusCanvas(false);
    });

    btnReset.addEventListener("click", function () {
      app.reset();
      updateStatus();
      focusCanvas(false);
    });

    document.getElementById("btnPower").addEventListener("click", function () {
      btnReset.click();
    });

    if (btnControlsCollapse && secondaryControls) {
      btnControlsCollapse.addEventListener("click", function () {
        setSecondaryControlsExpanded(secondaryControls.hidden);
      });
    }

    // iPhone browsers have no element fullscreen.
    if (!canvas.requestFullscreen && !canvas.webkitRequestFullscreen) {
      btnFullscreen.hidden = true;
      btnAppFullscreen.hidden = true;
    }

    // The help is a native <details>; Escape and a press elsewhere close it.
    const help = document.getElementById("help");
    document.addEventListener("pointerdown", function (e) {
      if (!help.contains(e.target)) help.open = false;
    });
    help.addEventListener("keydown", function (e) {
      if (e.key !== "Escape" || !help.open) return;
      help.open = false;
      help.querySelector("summary").focus();
    });

    if (btnFullscreen) {
      btnFullscreen.addEventListener("click", function () {
        toggleFullscreen();
      });
    }

    // The workspace fullscreen keeps the toolbar and the panels visible.
    if (btnAppFullscreen) {
      btnAppFullscreen.addEventListener("click", function () {
        const op = isAppFullscreen()
          ? exitFullscreen()
          : enterFullscreen(document.documentElement);
        Promise.resolve(op).catch(function () {
          // Fullscreen error - silently ignore
        });
        focusCanvas(true);
      });
    }

    onFullscreenChange = function () {
      updateFullscreenButton();
      updateAppFullscreenButton();
      resizeCrtCanvas();
      if (isViewportFullscreen()) showFullscreenHint();
      else removeFullscreenHint();
    };
    document.addEventListener("fullscreenchange", onFullscreenChange);
    document.addEventListener("webkitfullscreenchange", onFullscreenChange);

    bindToggleButton(btnTurbo, function (active) {
      app.setTurbo(active);
    });
    bindToggleButton(btnSioTurbo, function (active) {
      app.setSioTurbo(active);
    });
    bindToggleButton(btnAudio, function (active) {
      app.setAudioEnabled(active);
    });

    if (btnJoystick && joystickPanel) {
      btnJoystick.addEventListener("click", function () {
        setJoystickEnabled(joystickPanel.hidden);
        joystickPanel.scrollIntoView({ block: "nearest" });
      });
    }

    if (btnKeyboard && keyboardPanel) {
      btnKeyboard.addEventListener("click", function () {
        setKeyboardEnabled(keyboardPanel.hidden);
        keyboardPanel.scrollIntoView({ block: "nearest" });
      });
    }

    if (btnKeyboardMap) {
      btnKeyboardMap.addEventListener("click", function () {
        const nextMode = btnKeyboardMap.classList.contains("active")
          ? "original"
          : "translated";
        setKeyboardMappingMode(nextMode, true);
        focusCanvas(true);
      });
    }

    bindToggleButton(btnOptionOnStart, function (active) {
      app.setOptionOnStart(active);
    });

    if (memoryExpansionSelect) {
      memoryExpansionSelect.addEventListener("change", function () {
        try {
          window.localStorage.setItem("jsA8E.memoryExpansion", memoryExpansionSelect.value);
        } catch {
          // storage may be unavailable
        }
        app.setMemoryExpansion(memoryExpansionSelect.value);
        app.reset();
        updateStatus();
        focusCanvas(false);
      });
    }

    if (videoStandardSelect) {
      const currentStandard = window.A8EHw.createApi().VIDEO_STANDARD;
      videoStandardSelect.value = currentStandard;
      videoStandardSelect.addEventListener("change", function () {
        const next = videoStandardSelect.value;
        if (
          !window.confirm(
            "Switch to " + next.toUpperCase() + "? The page reloads and mounted disks are unloaded.",
          )
        ) {
          videoStandardSelect.value = currentStandard;
          return;
        }
        try {
          window.localStorage.setItem("jsA8E.videoStandard", next);
        } catch {
          // storage may be unavailable
        }
        window.location.reload();
      });
    }

    // A mouse press on an on-screen control must not take the focus from the
    // display: its blur handler releases all keys and latched modifiers.
    function keepFocus(e) {
      e.preventDefault();
    }

    function getKeyboardButtonFromTarget(target) {
      if (!atariKeyboard || !target || !target.closest) return null;
      const btn = target.closest("button.kbKey");
      if (!btn || !atariKeyboard.contains(btn)) return null;
      return btn;
    }

    function applyModifierButton(modifier, btn) {
      if (modifier === "shift") {
        setShiftModifier(!virtualModifiers.shift);
        flashVirtualKey(btn);
        return true;
      }
      if (modifier === "ctrl") {
        setCtrlModifier(!virtualModifiers.ctrl);
        flashVirtualKey(btn);
        return true;
      }
      return false;
    }

    function onKeyboardPointerDown(e) {
      const btn = getKeyboardButtonFromTarget(e.target);
      if (!btn) return;
      if (keyboardPanel && keyboardPanel.hidden) return;

      if (applyModifierButton(btn.getAttribute("data-modifier"), btn)) {
        focusCanvas(true);
        return;
      }

      const key = btn.getAttribute("data-key");
      if (!key) return;
      const code = btn.getAttribute("data-code") || "";
      const sdlSym = parseSdlSym(btn);

      e.preventDefault();
      if (btn.setPointerCapture) {
        try {
          btn.setPointerCapture(e.pointerId);
        } catch {
          // ignore capture errors
        }
      }

      releasePointerVirtualKey(e.pointerId);
      const sourceToken = "vkptr:" + e.pointerId;
      setButtonPressed(btn, sourceToken, true);
      if (app && app.onKeyDown) {
        app.onKeyDown(
          makeVirtualKeyEvent(key, code, undefined, sdlSym, sourceToken),
        );
      }
      pressedVirtualKeysByPointer.set(e.pointerId, {
        btn: btn,
        key: key,
        code: code,
        sdlSym: sdlSym,
        sourceToken: sourceToken,
        consumeShift: virtualModifiers.shift,
        consumeCtrl: virtualModifiers.ctrl,
      });
      focusCanvas(true);
    }

    function onKeyboardPointerLeave(e) {
      if ((e.buttons | 0) === 0) releasePointerVirtualKey(e.pointerId);
    }

    function onKeyboardAccessibilityKeyDown(e) {
      if (e.key !== "Enter" && e.key !== " ") return;
      const btn = getKeyboardButtonFromTarget(e.target);
      if (!btn) return;
      if (applyModifierButton(btn.getAttribute("data-modifier"), btn)) {
        e.preventDefault();
        return;
      }
      const key = btn.getAttribute("data-key");
      if (!key) return;
      pressVirtualKey(key, btn.getAttribute("data-code") || "", parseSdlSym(btn));
      flashVirtualKey(btn, 80);
      e.preventDefault();
    }

    if (atariKeyboard) {
      indexKeyboardButtons();
      atariKeyboard.addEventListener("mousedown", keepFocus);
      atariKeyboard.addEventListener("pointerdown", onKeyboardPointerDown);
      atariKeyboard.addEventListener("pointerleave", onKeyboardPointerLeave);
      // Keyboard accessibility fallback for focused on-screen key buttons.
      atariKeyboard.addEventListener("keydown", onKeyboardAccessibilityKeyDown);
    }

    function onJoystickPointerDown(e) {
      if (joystickPanel && joystickPanel.hidden) return;

      const target = e.target;
      const isFire =
        target === fireButton ||
        (target.closest && target.closest(".cx40-fire-housing"));
      if (isFire) {
        if (firePointerId !== null) return;
        firePointerId = e.pointerId;
        setJoystickFire(true);
      } else {
        if (stickPointerId !== null) return;
        stickPointerId = e.pointerId;
        joystickArea.classList.add("grabbing");
        processJoystickMove(e.clientX, e.clientY);
      }

      if (joystickArea.setPointerCapture) {
        try {
          joystickArea.setPointerCapture(e.pointerId);
        } catch {
          // ignore capture errors
        }
      }
      e.preventDefault();
      focusCanvas(true);
    }

    function onJoystickPointerEnd(e) {
      if (!endJoystickPointer(e.pointerId)) return;
      e.preventDefault();
      focusCanvas(true);
    }

    function onGlobalPointerEnd(e) {
      releasePointerVirtualKey(e.pointerId);
      if (endJoystickPointer(e.pointerId)) {
        e.preventDefault();
        focusCanvas(true);
      }
    }

    // Space and Enter work the focused fire button; the stick itself has the
    // arrow keys on the display.
    function onFireButtonKey(e) {
      if (e.key !== "Enter" && e.key !== " ") return;
      e.preventDefault();
      setJoystickFire(e.type === "keydown");
    }

    if (joystickArea && fireButton) {
      fireButton.addEventListener("keydown", onFireButtonKey);
      fireButton.addEventListener("keyup", onFireButtonKey);
      fireButton.addEventListener("blur", function () {
        if (firePointerId === null) setJoystickFire(false);
      });
      joystickArea.addEventListener("mousedown", keepFocus);
      joystickArea.addEventListener("pointerdown", onJoystickPointerDown);
      joystickArea.addEventListener("pointermove", handleJoystickPointerMove);
      joystickArea.addEventListener(
        "lostpointercapture",
        onJoystickPointerEnd,
      );
    }

    if (atariKeyboard || joystickArea) {
      document.addEventListener("pointerup", onGlobalPointerEnd);
      document.addEventListener("pointercancel", onGlobalPointerEnd);
    }

    function getLowercaseExtension(name) {
      if (!name) return "";
      const dot = name.lastIndexOf(".");
      if (dot < 0) return "";
      return name.substring(dot).toLowerCase();
    }

    // Returns the first .atr (preferred) or .xex entry of a ZIP archive, read
    // through the central directory.
    async function readDiskFromZip(buffer) {
      const view = new DataView(buffer);
      let end = buffer.byteLength - 22;
      while (end >= 0 && view.getUint32(end, true) !== 0x06054b50) end--;
      if (end < 0) throw new Error("Invalid ZIP archive.");

      const entries = [];
      let pos = view.getUint32(end + 16, true);
      for (let i = view.getUint16(end + 10, true); i > 0; i--) {
        if (view.getUint32(pos, true) !== 0x02014b50)
          {throw new Error("Invalid ZIP archive.");}
        const nameLength = view.getUint16(pos + 28, true);
        entries.push({
          name: new TextDecoder().decode(new Uint8Array(buffer, pos + 46, nameLength)),
          method: view.getUint16(pos + 10, true),
          size: view.getUint32(pos + 20, true),
          offset: view.getUint32(pos + 42, true),
        });
        pos +=
          46 + nameLength + view.getUint16(pos + 30, true) + view.getUint16(pos + 32, true);
      }

      function findByExtension(ext) {
        return entries.find(function (entry) {
          return getLowercaseExtension(entry.name) === ext;
        });
      }
      const entry = findByExtension(".atr") || findByExtension(".xex");
      if (!entry) throw new Error("ZIP archive does not contain .atr or .xex files.");
      const start =
        entry.offset +
        30 +
        view.getUint16(entry.offset + 26, true) +
        view.getUint16(entry.offset + 28, true);
      let data = buffer.slice(start, start + entry.size);
      if (entry.method === 8) {
        const inflated = new Blob([data])
          .stream()
          .pipeThrough(new window.DecompressionStream("deflate-raw"));
        data = await new Response(inflated).arrayBuffer();
      } else if (entry.method !== 0) {
        throw new Error("Unsupported ZIP compression: " + entry.name);
      }
      if (!data.byteLength) throw new Error("ZIP entry is empty: " + entry.name);
      return { buffer: data, name: entry.name };
    }

    async function resolveDiskInputFile(file) {
      const rawBuffer = await Util.readFileAsArrayBuffer(file);
      const name = (file && file.name) || "disk.atr";
      if (getLowercaseExtension(name) === ".zip") return readDiskFromZip(rawBuffer);
      return { buffer: rawBuffer, name: name };
    }

    function reportLoadError(name, err) {
      console.error("File load error:", err);
      window.alert("Could not load " + name + ": " + ((err && err.message) || err));
    }

    function attachFileInput(inputEl, handler, resolveFile) {
      if (!inputEl) return;
      inputEl.addEventListener("change", async function () {
        const file = inputEl.files && inputEl.files[0];
        if (!file) return;
        try {
          const resolved = resolveFile
            ? await resolveFile(file)
            : {
              buffer: await Util.readFileAsArrayBuffer(file),
              name: file.name,
            };
          await Promise.resolve(handler(resolved.buffer, resolved.name || file.name));
          updateStatus();
        } catch (e) {
          reportLoadError(file.name, e);
        }
        inputEl.value = "";
      });
    }

    attachFileInput(romOs, function (buf) {
      app.loadOsRom(buf);
    });

    attachFileInput(romBasic, function (buf) {
      app.loadBasicRom(buf);
    });

    attachFileInput(
      disk1,
      async function (buf, name) {
        await mountDiskToDrive(buf, name);
      },
      resolveDiskInputFile,
    );

    // Drag-and-drop ATR/XEX/ZIP and assembler sources onto the screen area or
    // the assembler editor.
    let assemblerUi = null;

    function isDiskFileName(name) {
      const ext = getLowercaseExtension(name);
      return ext === ".atr" || ext === ".xex" || ext === ".zip";
    }

    function autoStartAfterDiskLoad() {
      if (app.isRunning()) {
        return Promise.resolve(app.reset());
      } else if (app.isReady()) {
        return Promise.resolve(app.start()).then(function () {
          setButtons(true);
          focusCanvas(false);
        });
      }
      return Promise.resolve();
    }

    function mountDiskToDrive(buffer, name) {
      if (typeof app.loadDiskToDeviceSlotDetailed === "function") {
        return Promise.resolve(app.loadDiskToDeviceSlotDetailed(buffer, name, 0, null));
      }
      app.loadDiskToDeviceSlot(buffer, name, 0);
      return Promise.resolve(null);
    }

    function mountDiskAndAutoStart(buffer, name) {
      return mountDiskToDrive(buffer, name).then(function () {
        updateStatus();
        return autoStartAfterDiskLoad();
      });
    }

    async function handleScreenDrop(dataTransfer) {
      // Prefer actual File objects (from OS file manager or browser download bar).
      const files = dataTransfer.files;
      if (files && files.length > 0) {
        for (let i = 0; i < files.length; i++) {
          const file = files[i];
          if (isDiskFileName(file.name)) {
            try {
              const resolved = await resolveDiskInputFile(file);
              await mountDiskAndAutoStart(resolved.buffer, resolved.name);
            } catch (e) {
              reportLoadError(file.name, e);
            }
            return;
          }
        }
        const source = Array.from(files).find(function (file) {
          return getLowercaseExtension(file.name) === ".asm";
        });
        if (source && assemblerUi) {
          try {
            await assemblerUi.runDroppedSources(files);
          } catch (e) {
            reportLoadError(source.name, e);
          }
          return;
        }
      }

      // Fallback: URL dragged from another browser window (text/uri-list).
      // Note: this requires the remote server to send CORS headers.
      const uriList =
        dataTransfer.getData("text/uri-list") ||
        dataTransfer.getData("text/plain");
      if (uriList) {
        const url = uriList
          .split(/\r?\n/)
          .map(function (l) { return l.trim(); })
          .find(function (l) { return l.length > 0 && !l.startsWith("#"); });
        if (url && isDiskFileName(url)) {
          try {
            const response = await fetch(url);
            if (!response.ok) throw new Error("HTTP " + response.status);
            const buffer = await response.arrayBuffer();
            const name = decodeURIComponent(url.split("/").pop()) || "disk.atr";
            await mountDiskAndAutoStart(buffer, name);
          } catch (e) {
            console.error("Drop: failed to fetch URL (CORS?): " + url, e);
          }
        }
      }
    }

    // With filesOnly the zone leaves dragged text to the browser.
    function attachDropZone(zone, filesOnly) {
      if (!zone) return;
      function isAccepted(e) {
        return (
          !!e.dataTransfer &&
          (!filesOnly || Array.from(e.dataTransfer.types).includes("Files"))
        );
      }
      zone.addEventListener("dragover", function (e) {
        if (!isAccepted(e)) return;
        e.preventDefault();
        e.stopPropagation();
        zone.classList.add("drag-over");
      });
      zone.addEventListener("dragleave", function (e) {
        if (!zone.contains(e.relatedTarget)) zone.classList.remove("drag-over");
      });
      zone.addEventListener("drop", function (e) {
        zone.classList.remove("drag-over");
        if (!isAccepted(e)) return;
        e.preventDefault();
        e.stopPropagation();
        handleScreenDrop(e.dataTransfer).catch(function (err) {
          console.error("Drop error:", err);
        });
      });
    }

    attachDropZone(screenViewport, false);
    attachDropZone(document.getElementById("assemblerPanel"), true);

    // Keyboard input forwarded to emulator.
    function isMetaKeyEvent(e) {
      return !!e && (e.key === "Meta" || !!e.metaKey);
    }

    function onCanvasKeyDown(e) {
      if (isMetaKeyEvent(e)) return;
      syncPhysicalKeyVisual(e, true);
      const ev = normalizePhysicalKeyEvent(e, true);
      if (!ev) {
        e.preventDefault();
        return;
      }
      if (app.onKeyDown(ev)) e.preventDefault();
    }

    function onCanvasKeyUp(e) {
      if (isMetaKeyEvent(e)) return;
      syncPhysicalKeyVisual(e, false);
      const ev = normalizePhysicalKeyEvent(e, false);
      if (!ev) {
        e.preventDefault();
        return;
      }
      if (app.onKeyUp(ev)) e.preventDefault();
    }

    function onWindowModifierKeyDown(e) {
      if (!shouldTrackGlobalModifierEvent()) return;
      trackPhysicalModifier(e, true);
    }

    function onWindowModifierKeyUp(e) {
      if (!shouldTrackGlobalModifierEvent()) return;
      trackPhysicalModifier(e, false);
    }

    function releaseInputState() {
      clearPhysicalModifiers();
      clearPhysicalKeyVisuals();
      resetKeyboardControls();
      resetJoystickControls();
      if (app && app.releaseAllKeys) app.releaseAllKeys();
    }

    canvas.addEventListener("keydown", onCanvasKeyDown);
    canvas.addEventListener("keyup", onCanvasKeyUp);
    window.addEventListener("keydown", onWindowModifierKeyDown);
    window.addEventListener("keyup", onWindowModifierKeyUp);
    // F11 toggles emulator fullscreen; capture phase runs before canvas handlers
    // so the emulator never sees the key and the browser's native F11 is suppressed.
    window.addEventListener(
      "keydown",
      function (e) {
        if (e.key === "F11") {
          e.preventDefault();
          e.stopPropagation();
          toggleFullscreen();
        }
      },
      true,
    );
    canvas.addEventListener("blur", releaseInputState);
    window.addEventListener("blur", releaseInputState);

    // Attempt auto-load from repo root (works when serving repo root).
    Promise.all([
      Util.fetchOptional("../ATARIXL.ROM"),
      Util.fetchOptional("../ATARIBAS.ROM"),
    ]).then(function (res) {
      try {
        if (res[0]) app.loadOsRom(res[0]);
        if (res[1]) app.loadBasicRom(res[1]);
      } catch (e) {
        console.error("Auto-load error:", e);
      }
      updateStatus();
    });

    updateStatus();
    updateFullscreenButton();
    setSecondaryControlsExpanded(false, true);
    setKeyboardMappingMode(getKeyboardMappingModeFromUi(), true);
    if (btnJoystick && joystickPanel) {
      setJoystickEnabled(btnJoystick.classList.contains("active"));
    }
    if (btnKeyboard && keyboardPanel) {
      const keyboardActive = !isMobile();
      setKeyboardEnabled(keyboardActive);
    }

    // H: device file manager panel
    if (window.A8EHostFsUI && app) {
      window.A8EHostFsUI.init({
        app: app,
        panel: document.getElementById("hostfsPanel"),
        button: btnHostFs,
      });
    }

    if (window.A8EAssemblerUI && app) {
      assemblerUi = window.A8EAssemblerUI.init({
        app: app,
        panel: document.getElementById("assemblerPanel"),
        button: btnAssembler,
        onMediaChanged: updateStatus,
        focusCanvas: focusCanvas,
      });
    }

    currentApp = app;
    if (
      window.A8EAutomation &&
      typeof window.A8EAutomation.attach === "function"
    ) {
      window.A8EAutomation.attach({
        app: app,
        canvas: canvas,
        // Called from the panels too, so the page must stay where it is.
        focusCanvas: function () {
          focusCanvas(true);
        },
        updateStatus: updateStatus,
      });
    }

    if (window.A8ESnapshotUI && app) {
      window.A8ESnapshotUI.init({
        app: app,
        panel: document.getElementById("snapshotPanel"),
        button: btnSnapshots,
        onMediaChanged: updateStatus,
        focusCanvas: focusCanvas,
      });
    }
  }

  window.A8EUI = {
    boot: boot,
    iconMarkup: iconMarkup,
    setIcon: setIcon,
    setToggle: setToggle,
    getApp: function () {
      return currentApp;
    },
  };
})();
