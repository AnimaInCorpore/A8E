# Rendering / CRT

> Hardware emulation reference: Before implementing any Atari 800 XL PAL machine related hardware emulation, use the [AHRM](/AHRM/index.md) as reference.

- Files: `jsA8E/js/render/gl.js`, `jsA8E/js/render/software.js`, `jsA8E/js/render/palette.js`, `jsA8E/js/render/shaders/webgl2.vert.glsl`, `jsA8E/js/render/shaders/webgl2.decode.frag.glsl`, `jsA8E/js/render/shaders/webgl2.crt.frag.glsl`, `jsA8E/js/render/shaders/webgl1.vert.glsl`, `jsA8E/js/render/shaders/webgl1.decode.frag.glsl`, `jsA8E/js/render/shaders/webgl1.crt.frag.glsl`
- Purpose: convert emulator frame data into display output.
- Status: verified on 2026-12-29 (`implemented`).
- Notes: WebGL uses a two-pass path (decode pass, then CRT post-process pass). The scene texture has one texel per hires pixel. The CRT shader filters on half pixels and scan lines, simulates the composite signal's color smear and applies scan lines, vignette, shadow mask and tube corners. `webgl1.crt.frag.glsl` and `webgl2.crt.frag.glsl` are the same shader in two GLSL versions; change them together, and together with the uniforms that `gl.js` sets. `gl.js` fetches them with `cache: "no-cache"`, so a cached shader never outlives a site update; software rendering is fallback if WebGL/shaders fail. Frame presentation now copies the completed emulation buffer into a dedicated present buffer before `paint()`, so the renderer only samples a fully finished frame, and WebGL contexts avoid low-latency/desynchronized mode to reduce visible tearing during frame delivery.
- Issues: full shader/render path requires HTTP serving; `file://` cannot fully initialize fetch-based assets.
- Todo: keep CRT visual tuning and software fallback parity documented.
