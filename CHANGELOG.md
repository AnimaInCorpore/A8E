# Changelog

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

All notable changes to this project will be documented in this file.

## v1.5.0 - 2026-12-29

### Added
- Dropping an `.asm` file on the display or the assembler editor of `jsA8E` opens it in the editor, assembles it and runs it. Other source files dropped with it are stored in HostFS for `.include`.

### Changed
- The CRT shader of `jsA8E` reads 9 instead of 16 texels per screen pixel and draws the same picture faster.
- The on-screen joystick of `jsA8E` is drawn from above after photos of a real CX40, with the hexagonal stick, the rubber boot and the ring, and without the cord.
- The on-screen keyboard of `jsA8E` follows a photo of a real 800 XL more closely: textured case with bevelled corners and slots on three sides, dished key caps, brushed aluminium, smoked name strip and technical lettering.
- The assembler editor of `jsA8E` opens directly below the display.
- The release files for macOS and Windows (MinGW) contain SDL 2 and need no other library. The macOS file without `arm64` in its name is for Intel Macs. The files of v1.4.0 were replaced accordingly.

### Fixed
- Wrong colors in `jsA8E` after a site update, when the browser combined the new program with an outdated shader from its cache.

## v1.4.0 - 2026-12-29

### Added
- `jsA8E` automation API (`window.A8EAutomation`), a headless Node runtime (`headless.js`) and an MCP server (`mcp_server.js`).
- `jsA8E` snapshots that save and restore the whole machine, including HostFS.
- `jsA8E` source-level debugger with breakpoints and stepping, and assembler support for includes, local labels, `.rept` and `END`.
- The undocumented opcodes ANE (`$8B`) and LXA (`$AB`) in both cores.
- The Altirra Hardware Reference Manual as Markdown in `AHRM/`, and an explicit GPLv2 license.
- NTSC machines in native `A8E` (`-n`) and browser `jsA8E` (Video selector, `videoStandard` headless option): 262 lines, 1.79 MHz, the AHRM D.2 NTSC palette, and `$D014` = `$0F`. Based on PR #5 by Leonel Rivas.
- Extended memory from AHRM 2.7 in both cores: 130XE 128K, RAMBO 192K/320K/576K/1088K, and COMPY 320K/576K, including separate ANTIC access (native `-128K` ... `-1088R`, browser Memory selector, `memoryExpansion` headless option). Based on PR #5 by Leonel Rivas.
- Browser `jsA8E` workspace fullscreen button and a HostFS Run button for `.XEX` files (from PR #5 by Leonel Rivas).
- The console speaker (keyclick) and the sound of disk loading in both cores.
- `implementation/HARDWARE_MODEL.md` describes what both cores emulate and lists the known deviations.

### Changed
- Native `A8E` uses SDL 2 instead of SDL 1.2.
- Both cores now emulate CPU, ANTIC, GTIA and POKEY cycle by cycle after the AHRM. Register writes, interrupts, WSYNC, DMA and mid-line changes take effect on their real cycle or color clock.
- POKEY sound and timer IRQs come from the same counters. The output follows the AHRM model of DAC weights, saturation and the XL's amplifier stages.
- The SIO command line now frames disk commands.
- PIA port B now has a data direction register in both cores; input lines read the pull-ups and the ROM mapping follows the port pins (AHRM 2.5, 2.6).
- The on-screen keyboard and joystick of `jsA8E` look like the real 800 XL and CX40, and the interface looks and works the same in Chrome and Firefox, on phones, tablets and desktops.
- `jsA8E` no longer loads icons, fonts or libraries from other servers.
- The browser presents only finished frames, which reduces tearing.
- The documentation names the AHRM as the reference for hardware emulation and describes the hardware behavior in one place.

### Fixed
- The XEX boot loader now tests both bytes of RUNAD/INITAD, so programs with zero-page entry points start (from PR #5 by Leonel Rivas).
- Programs that write AUDF after STIMER get their timer IRQs (reported through PR #5 by Leonel Rivas).
- A second key pressed while another is held no longer registers at once, as on the real keyboard.
- Native audio no longer goes silent when SDL negotiates a different device format.
- Restoring a `jsA8E` snapshot no longer loses RAM that sits under a banked-out ROM.
- Browser interface: Start stayed disabled and settings showed "off" in worker mode, SHIFT and CONTROL lost their latch on a mouse click, the page was too wide on phones, and disk errors only showed in the console.
- Native `A8E` now ignores out-of-range SDL keysyms (e.g. macOS Command/LGUI) when mapping to Atari key codes; previously hitting ⌘ would index past the key table and crash the emulator.

## v1.3.0 - 2026-03-03

### Added
- Assembler editor panel in `jsA8E` that works with HostFS, with keyboard shortcuts.

## v1.2.0 - 2026-02-23

### Added
- H: device with a HostFS file manager in `jsA8E`.
- `jsA8E` can run the emulation and its sound in a Web Worker.
- `jsA8E` loads disks and programs from `.zip` archives.
- GitHub builds and release files for Linux, macOS and Windows.

### Changed
- Native `A8E` build caption/version is now injected at compile time from `jsA8E/version.json` (with `dev` fallback when unavailable).
- Browser `jsA8E` frame timing now accumulates CPU cycles and runs whole-frame steps with capped catch-up to reduce visible speed jitter.
- Browser rendering now requests `desynchronized` WebGL contexts and hints `canvas` transforms for smoother presentation.
- POKEY audio mixing with non-linear volume and soft clipping.

### Fixed
- Hardened `jsA8E` SIO disk sector access checks across read/write/verify paths to reject invalid offsets consistently.

## v1.1.1 - 2026-02-17

### Changed
- XEX boot-loader handling in native `A8E` and browser `jsA8E` now chooses a non-overlapping temporary sector buffer and patches loader buffer addresses dynamically.

### Fixed
- XEX-to-ATR conversion now rejects images whose segments overlap reserved boot-loader memory, preventing invalid boot media generation.

## v1.1.0 - 2026-02-17

### Added
- Direct `.xex` program loading support in both native `A8E` and browser `jsA8E` paths.
- XEX-to-ATR conversion with segment normalization to support multi-segment files in both implementations.

### Changed
- Embedded XEX boot loader updated to handle `INITAD`/`RUNAD` flow more robustly across native and JS builds.
- Documentation updated to describe ATR/XEX loading behavior and usage.

### Fixed
- Corrected inclusive segment end-copy behavior (off-by-one) in the XEX boot loader for native and JS.
- Added failure handling for invalid/unsupported XEX conversion paths to avoid mounting bad disk data.

## v1.0.1 - 2026-02-13

### Added
- Automated release workflow to update `jsA8E/version.json` from the published Git tag.
- Runtime build version display in `jsA8E` (`version.json` + `js/app/version.js`).
- Help tooltip legend for ROM status and top-menu icons in `jsA8E`.

### Changed
- Improved browser keyboard handling in `jsA8E` with printable key normalization and side-specific modifier mapping.
- Refined on-screen keyboard typography and responsive key label sizing in `jsA8E`.

### Fixed
- Native `A8E` event loop now forwards only keyboard events to `AtariIoKeyboardEvent`, avoiding non-key event forwarding.
