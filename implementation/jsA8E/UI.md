# UI / Interface

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `jsA8E/index.html`, `jsA8E/style.css`, `jsA8E/icons.svg`, `jsA8E/js/app/{a8e,ui,hostfs_ui,assembler_ui,snapshot_ui,version}.js`; the assembler itself is `jsA8E/js/core/assembler_core.js` and `jsA8E/js/core/assembler/`
- Purpose: browser controls and status.
- Status: verified on 2026-12-29 (`implemented`; checked in Chrome and Firefox at phone, tablet and desktop sizes).

## Toolbar

- The first row stays visible: load disk, run/pause, reset, audio, joystick, keyboard. `btnControlsCollapse` shows the second row: ROMs, machine options and panels.
- Run/pause changes at once and locks both buttons until the request is done, then follows the real running state.
- `videoStandardSelect` stores `jsA8E.videoStandard` and reloads the page, because the video standard is fixed when the core scripts load. `memoryExpansionSelect` stores `jsA8E.memoryExpansion` and restarts the machine with its media.
- Loading a disk from the file picker does not reset the machine, so disks can be flipped. Dropping a disk image or `.XEX` on the display or the assembler editor boots it, dropping an `.asm` file runs it (see Panels).
- `readDiskFromZip` reads disk ZIPs (stored or deflated entries, `DecompressionStream("deflate-raw")`). Load errors are shown to the user.
- `btnFullscreen` shows only the display in fullscreen, `btnAppFullscreen` the whole page. `enterFullscreen` leaves the other mode first.

## Look and Behavior

- One palette, taken from the 800 XL and the CX40. Palette, sizes, radii and fonts are custom properties in `:root` of `style.css`. Buttons, file inputs and selects use `.btn`, `.icon-btn`, `.toggle-btn`, `.fileBtn` and `.field`.
- No external assets: icons are `<use href="icons.svg#name">`, fonts are system fonts. Change an icon with `A8EUI.setIcon`. Never replace a button's `innerHTML`; a click in progress would be lost.
- `A8EUI.setToggle` keeps the `active` class and `aria-pressed` (settings) or `aria-expanded` (panels) together. The `aria-label` stays; the `title` names the next action.
- The page scrolls as a whole. The toolbar sticks to the top from 601 x 600 px on. `resizeDisplayCanvas` fits the display above the keyboard and puts the joystick beside or below it, whichever leaves the larger picture. `--topbar-h` is the scroll padding.
- Panels share `panel`, `panel-title`, `panel-toolbar` (all actions, in labeled groups) and `panel-status`.
- The help is a native `<details>`; Escape or a press elsewhere closes it.
- `updateStatus` follows the app's getters, so a snapshot or the automation API keeps the toolbar right.

## On-Screen Keyboard

- Modeled after a photo of a real 800 XL from above: textured cream top with bevelled corners, slots on three sides, badge and cartridge door; dark deck with one black key well; brushed aluminium console keys, smoked name strip with golden edges, power light. Only the cream top is lower than the original.
- `--grain` and `--brushed` are neutral gray noise images, small inline SVGs with `feTurbulence`. `background-blend-mode: overlay` puts them on any color or gradient. Their contrast is the first factor of the color matrix; keep it low.
- Every size derives from the key unit `--u`, limited by the window width and height. A key's width is its flex weight `--w`. Buttons touch each other, so there are no dead gaps; `::before` draws the skirt of the cap, `::after` its top.
- Below 780 px the console keys move under the rows and POWER is hidden.
- POWER does what the Reset button does, a power cycle. The `powered` class lights the lamp while the machine runs. The RESET key is the warm reset (F5).
- SHIFT and CONTROL latch for the next key. `mousedown` is cancelled on keyboard and joystick, because taking the focus from the display would release the latch.

## On-Screen Joystick

- One inline SVG of a CX40 seen from above, viewBox 320 x 320, modeled after photos: textured case, gloss black surround with the orange dashes and direction marks, rubber boot, hexagonal stick. No cord. The fire button is a real button on top of it.
- `ui.js` sets `--tilt-x` and `--tilt-y`, the way of the stick's cap in SVG units. Each `cx40-tilt` layer follows by its share `--d`. The six `cx40-face` sides stretch between boot and cap. Their `--b` and `--c` are chosen so that the edge at the boot stays in place and the other one moves with the cap.
- Eight equal sectors around the resting stick give the directions. Stick and fire track separate pointers. Space or Enter works the focused fire button, and losing the focus centers the stick.

## Panels

- HostFS (H:) lists, uploads, downloads, deletes and sorts files; `.XEX` files have a Run button that mounts them in D1:. The status bar counts free sectors like DOS (999 sectors of 128 bytes).
- The assembler edits sources in HostFS. Assembling writes a DOS-loadable `.XEX` named after the source. Run saves first, then assembles and boots.
  - `runDroppedSources` takes dropped files: the first `.asm` goes to the editor and runs, other source files go to HostFS first. It asks before it replaces unsaved text. Afterwards the page shows the display with the editor fitted into the room below it.
  - Directives: `.include`, `.define`/`.undef`, `.macro`/`.endmacro` (`.endm`), `.local`, `.if` and its relatives, `.ORG`/`ORG`/`*=`, `.RUN`/`RUN`, `.DS`/`.RES`, `.BYTE`/`.DB`, `.WORD`/`.DW`/`.ADDR`, `.LOBYTES`, `.HIBYTES`, `.TEXT`, `.ASSERT`, `.ERROR`, `.END`/`END`. `.SEGMENT`, `.IMPORT` and `.GLOBAL` are accepted without effect.
  - The gutter sets breakpoints by source line. After a stop, Step, Step Over and Continue replace Run, and the status line shows the registers.
  - Shortcuts: `Ctrl+S` save, `Ctrl+Shift+B` assemble, `Ctrl+Enter` run or continue.
- Snapshots have one quick slot in IndexedDB plus export and import, through the same calls as the automation API.
- `window.A8EAutomation` is the public interface for tools; `window.A8EUI.getApp()` is the low-level way in.

## Issues

- HostFS is flat: folders are not kept, and files with the same name overwrite each other.
- Not checked: Safari, a physical phone, a screen reader, and real fullscreen (automated browsers refuse it).

## Todo

- Emit relocatable objects, so `.SEGMENT`, `.IMPORT` and `.GLOBAL` can work.
