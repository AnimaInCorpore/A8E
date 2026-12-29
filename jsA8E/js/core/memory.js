(function () {
  "use strict";

  /* XEX boot loader - same 6502 code as the C implementation.
     See A8E/AtariIo.c for the fully commented assembly listing. */
  const XEX_BOOT_LOADER = [
    /* boot header */
    0x00, 0x03, 0x00, 0x07, 0x07, 0x07, 0x60,
    /* entry: clear RUNAD/INITAD, init state */
    0xA9, 0x00, 0x8D, 0xE0, 0x02, 0x8D, 0xE1, 0x02,
    0x8D, 0xE2, 0x02, 0x8D, 0xE3, 0x02, 0x85, 0x48,
    0xA9, 0x04, 0x85, 0x49, 0xA9, 0x00, 0x85, 0x4A,
    /* parse_header */
    0x20, 0x84, 0x07, 0xC9, 0xFF, 0xD0, 0x52,
    0x20, 0x84, 0x07, 0xC9, 0xFF, 0xD0, 0x4B,
    0x20, 0x84, 0x07, 0x85, 0x43,
    0x20, 0x84, 0x07, 0x85, 0x44,
    0x20, 0x84, 0x07, 0x85, 0x45,
    0x20, 0x84, 0x07, 0x85, 0x46,
    /* copy_loop */
    0x20, 0x84, 0x07, 0xA0, 0x00, 0x91, 0x43,
    0xE6, 0x43, 0xD0, 0x02, 0xE6, 0x44,
    /* check_end */
    0xA5, 0x44, 0xC5, 0x46, 0x90, 0xED, 0xD0, 0x06,
    0xA5, 0x45, 0xC5, 0x43, 0xB0, 0xE5,
    /* check_init: call INITAD if set (16-bit test, zero page is valid) */
    0xAD, 0xE2, 0x02, 0x0D, 0xE3, 0x02, 0xF0, 0xBB,
    0xA9, 0x07, 0x48, 0xA9, 0x6C, 0x48, 0x6C, 0xE2, 0x02,
    /* return from INIT: clear INITAD, loop */
    0xA9, 0x00, 0x8D, 0xE2, 0x02, 0x8D, 0xE3, 0x02,
    0x4C, 0x1F, 0x07,
    /* run_addr: jump through RUNAD if set (16-bit test, zero page is valid) */
    0xAD, 0xE0, 0x02, 0x0D, 0xE1, 0x02, 0xF0, 0x03, 0x6C, 0xE0, 0x02,
    /* done */
    0x60,
    /* get_byte */
    0xA5, 0x48, 0xD0, 0x03, 0x20, 0x95, 0x07,
    0xA6, 0x47, 0xBD, 0x00, 0x06, 0xE6, 0x47, 0xC6, 0x48, 0x60,
    /* read_sector */
    0xA9, 0x31, 0x8D, 0x00, 0x03,
    0xA9, 0x01, 0x8D, 0x01, 0x03,
    0xA9, 0x52, 0x8D, 0x02, 0x03,
    0xA9, 0x40, 0x8D, 0x03, 0x03,
    0xA9, 0x00, 0x8D, 0x04, 0x03,
    0xA9, 0x06, 0x8D, 0x05, 0x03,
    0xA9, 0x07, 0x8D, 0x06, 0x03,
    0xA9, 0x80, 0x8D, 0x08, 0x03,
    0xA9, 0x00, 0x8D, 0x09, 0x03,
    0xA5, 0x49, 0x8D, 0x0A, 0x03,
    0xA5, 0x4A, 0x8D, 0x0B, 0x03,
    0x20, 0x59, 0xE4,
    0xE6, 0x49, 0xD0, 0x02, 0xE6, 0x4A,
    0xA9, 0x00, 0x85, 0x47,
    0xA9, 0x80, 0x85, 0x48,
    0x60
  ];
  const XEX_BOOT_LOADER_BASE = 0x0700;
  const XEX_BOOT_PATCH_GETBYTE_BUF_LO = 0x078e - XEX_BOOT_LOADER_BASE;
  const XEX_BOOT_PATCH_GETBYTE_BUF_HI = 0x078f - XEX_BOOT_LOADER_BASE;
  const XEX_BOOT_PATCH_DBUF_LO = 0x07aa - XEX_BOOT_LOADER_BASE;
  const XEX_BOOT_PATCH_DBUF_HI = 0x07af - XEX_BOOT_LOADER_BASE;
  const XEX_BOOT_LOADER_RESERVED_START = 0x0700;
  const XEX_BOOT_LOADER_RESERVED_END = 0x087f;
  const XEX_SEGMENT_MARKER = 0xff;

  const ATR_HEADER_SIZE = 16;
  const ATR_SECTOR_SIZE = 128;
  const ATR_BOOT_SECTOR_COUNT = 3;
  const ATR_BOOT_LOADER_SIZE = ATR_BOOT_SECTOR_COUNT * ATR_SECTOR_SIZE;
  const ATR_DATA_OFFSET = ATR_HEADER_SIZE + ATR_BOOT_LOADER_SIZE;

  function sanitizePortB(value) {
    return ((value & 0x83) | 0x7c) & 0xff;
  }

  function cloneRange(range) {
    if (!range || typeof range !== "object") return null;
    const out = {
      start: range.start & 0xffff,
      end: range.end & 0xffff,
      length:
        typeof range.length === "number"
          ? Math.max(0, range.length | 0)
          : ((range.end - range.start + 1) | 0),
    };
    if (range.kind) out.kind = String(range.kind);
    if (range.name) out.name = String(range.name);
    if (range.protected) out.protected = true;
    if (range.romBacked) out.romBacked = true;
    return out;
  }

  function cloneXexPreflightReport(report) {
    if (!report || typeof report !== "object") return null;
    return {
      ok: !!report.ok,
      phase: report.phase ? String(report.phase) : null,
      code: report.code ? String(report.code) : null,
      message: report.message ? String(report.message) : null,
      byteLength: report.byteLength >>> 0,
      normalizedByteLength: report.normalizedByteLength >>> 0,
      segmentCount: report.segmentCount >>> 0,
      segments: Array.isArray(report.segments)
        ? report.segments.map(function (segment) {
            return {
              index: segment.index | 0,
              start: segment.start & 0xffff,
              end: segment.end & 0xffff,
              length: segment.length >>> 0,
            };
          })
        : [],
      loaderRange: cloneRange(report.loaderRange),
      bufferAddress:
        typeof report.bufferAddress === "number"
          ? report.bufferAddress & 0xffff
          : null,
      bufferRange: cloneRange(report.bufferRange),
      protectedRegions: Array.isArray(report.protectedRegions)
        ? report.protectedRegions.map(cloneRange).filter(Boolean)
        : [],
      overlaps: Array.isArray(report.overlaps)
        ? report.overlaps.map(function (entry) {
            return {
              segmentIndex: entry.segmentIndex | 0,
              segmentStart: entry.segmentStart & 0xffff,
              segmentEnd: entry.segmentEnd & 0xffff,
              regionKind: String(entry.regionKind || ""),
              regionName: String(entry.regionName || ""),
              regionStart: entry.regionStart & 0xffff,
              regionEnd: entry.regionEnd & 0xffff,
              overlapStart: entry.overlapStart & 0xffff,
              overlapEnd: entry.overlapEnd & 0xffff,
              overlapLength: entry.overlapLength >>> 0,
              protected: !!entry.protected,
              romBacked: !!entry.romBacked,
            };
          })
        : [],
      runAddress:
        typeof report.runAddress === "number" ? report.runAddress & 0xffff : null,
      initAddress:
        typeof report.initAddress === "number" ? report.initAddress & 0xffff : null,
      portB: typeof report.portB === "number" ? report.portB & 0xff : null,
      bankState: report.bankState
        ? {
            portB: report.bankState.portB & 0xff,
            basicEnabled: !!report.bankState.basicEnabled,
            osEnabled: !!report.bankState.osEnabled,
            floatingPointEnabled: !!report.bankState.floatingPointEnabled,
            selfTestEnabled: !!report.bankState.selfTestEnabled,
            basicRomLoaded: !!report.bankState.basicRomLoaded,
            osRomLoaded: !!report.bankState.osRomLoaded,
            floatingPointRomLoaded: !!report.bankState.floatingPointRomLoaded,
            selfTestRomLoaded: !!report.bankState.selfTestRomLoaded,
          }
        : null,
    };
  }

  function makeXexError(report, name) {
    const err = new Error(
      (report && report.message ? String(report.message) : "XEX preflight failed") +
        (name ? ": " + String(name) : ""),
    );
    err.code = report && report.code ? String(report.code) : "xex_preflight_failed";
    err.phase = "xex_preflight_failed";
    err.details = {
      name: name ? String(name) : "",
      xexPreflight: cloneXexPreflightReport(report),
    };
    return err;
  }

  function skipXexSegmentMarkers(bytes, startIndex) {
    let i = startIndex | 0;
    while (
      i + 1 < bytes.length &&
      bytes[i] === XEX_SEGMENT_MARKER &&
      bytes[i + 1] === XEX_SEGMENT_MARKER
    ) {
      i += 2;
    }
    return i;
  }

  function isXexFile(name) {
    if (!name) return false;
    const dot = name.lastIndexOf(".");
    if (dot < 0) return false;
    const ext = name.substring(dot).toLowerCase();
    return ext === ".xex";
  }

  function normalizeXex(xexBytes) {
    let i = 0;
    let total = 0;
    let foundSegment = false;

    while (i < xexBytes.length) {
      i = skipXexSegmentMarkers(xexBytes, i);

      if (i >= xexBytes.length) break;
      if (i + 3 >= xexBytes.length) {
        return {
          ok: false,
          code: "xex_truncated_header",
          message: "XEX segment header is truncated",
        };
      }

      const start = (xexBytes[i] & 0xff) | ((xexBytes[i + 1] & 0xff) << 8);
      const end = (xexBytes[i + 2] & 0xff) | ((xexBytes[i + 3] & 0xff) << 8);
      if (end < start) {
        return {
          ok: false,
          code: "xex_invalid_segment_range",
          message: "XEX segment end address precedes the start address",
        };
      }

      const segmentSize = end - start + 1;
      i += 4;
      if (i + segmentSize > xexBytes.length) {
        return {
          ok: false,
          code: "xex_truncated_segment",
          message: "XEX segment data is truncated",
        };
      }

      total += 6 + segmentSize;
      i += segmentSize;
      foundSegment = true;
    }

    if (!foundSegment) {
      return {
        ok: false,
        code: "xex_no_segments",
        message: "XEX file does not contain any loadable segments",
      };
    }

    const normalized = new Uint8Array(total);
    const segments = [];
    const vectorBytes = Object.create(null);
    let out = 0;
    i = 0;

    while (i < xexBytes.length) {
      i = skipXexSegmentMarkers(xexBytes, i);

      if (i >= xexBytes.length) break;
      if (i + 3 >= xexBytes.length) {
        return {
          ok: false,
          code: "xex_truncated_header",
          message: "XEX segment header is truncated",
        };
      }

      const startLo = xexBytes[i] & 0xff;
      const startHi = xexBytes[i + 1] & 0xff;
      const endLo = xexBytes[i + 2] & 0xff;
      const endHi = xexBytes[i + 3] & 0xff;
      const start2 = startLo | (startHi << 8);
      const end2 = endLo | (endHi << 8);
      if (end2 < start2) {
        return {
          ok: false,
          code: "xex_invalid_segment_range",
          message: "XEX segment end address precedes the start address",
        };
      }

      const segmentSize2 = end2 - start2 + 1;
      i += 4;
      if (i + segmentSize2 > xexBytes.length) {
        return {
          ok: false,
          code: "xex_truncated_segment",
          message: "XEX segment data is truncated",
        };
      }

      normalized[out++] = XEX_SEGMENT_MARKER;
      normalized[out++] = XEX_SEGMENT_MARKER;
      normalized[out++] = startLo;
      normalized[out++] = startHi;
      normalized[out++] = endLo;
      normalized[out++] = endHi;
      normalized.set(xexBytes.subarray(i, i + segmentSize2), out);
      segments.push({
        index: segments.length | 0,
        start: start2,
        end: end2,
        length: segmentSize2,
        data: xexBytes.slice(i, i + segmentSize2),
      });
      for (let offset = 0; offset < segmentSize2; offset++) {
        const addr = (start2 + offset) & 0xffff;
        if (addr >= 0x02e0 && addr <= 0x02e3) {
          vectorBytes[addr] = xexBytes[i + offset] & 0xff;
        }
      }
      out += segmentSize2;
      i += segmentSize2;
    }

    if (out !== normalized.length) {
      return {
        ok: false,
        code: "xex_normalization_failed",
        message: "XEX normalization produced an unexpected byte count",
      };
    }

    return {
      ok: true,
      normalizedXex: normalized,
      segments: segments,
      runAddress:
        vectorBytes[0x02e0] !== undefined && vectorBytes[0x02e1] !== undefined
          ? (vectorBytes[0x02e0] & 0xff) | ((vectorBytes[0x02e1] & 0xff) << 8)
          : null,
      initAddress:
        vectorBytes[0x02e2] !== undefined && vectorBytes[0x02e3] !== undefined
          ? (vectorBytes[0x02e2] & 0xff) | ((vectorBytes[0x02e3] & 0xff) << 8)
          : null,
    };
  }

  function xexSegmentOverlapsRange(normalizedXex, rangeStart, rangeEnd) {
    let i = 0;

    while (i + 5 < normalizedXex.length) {
      if (
        normalizedXex[i] !== XEX_SEGMENT_MARKER ||
        normalizedXex[i + 1] !== XEX_SEGMENT_MARKER
      )
        {return true;}

      const start = (normalizedXex[i + 2] & 0xff) | ((normalizedXex[i + 3] & 0xff) << 8);
      const end = (normalizedXex[i + 4] & 0xff) | ((normalizedXex[i + 5] & 0xff) << 8);
      if (end < start) return true;
      const segmentSize = end - start + 1;

      if (!(end < rangeStart || start > rangeEnd)) return true;
      if (i + 6 + segmentSize > normalizedXex.length) return true;

      i += 6 + segmentSize;
    }

    return false;
  }

  function chooseXexBootBuffer(normalizedXex) {
    let candidate;

    if (!xexSegmentOverlapsRange(normalizedXex, 0x0600, 0x067f)) return 0x0600;

    for (candidate = 0x0880; candidate <= 0x4f80; candidate += 0x80) {
      if (!xexSegmentOverlapsRange(normalizedXex, candidate, candidate + 0x7f))
        {return candidate;}
    }

    for (candidate = 0x5800; candidate <= 0x9f80; candidate += 0x80) {
      if (!xexSegmentOverlapsRange(normalizedXex, candidate, candidate + 0x7f))
        {return candidate;}
    }

    return -1;
  }

  function buildXexBootLoader(bufferAddr) {
    const loader = XEX_BOOT_LOADER.slice();
    loader[XEX_BOOT_PATCH_GETBYTE_BUF_LO] = bufferAddr & 0xff;
    loader[XEX_BOOT_PATCH_GETBYTE_BUF_HI] = (bufferAddr >> 8) & 0xff;
    loader[XEX_BOOT_PATCH_DBUF_LO] = bufferAddr & 0xff;
    loader[XEX_BOOT_PATCH_DBUF_HI] = (bufferAddr >> 8) & 0xff;
    return loader;
  }

  function createPredictedBankState(mediaState, portB) {
    const effectivePortB = sanitizePortB(portB | 0);
    return {
      portB: effectivePortB,
      basicEnabled: (effectivePortB & 0x02) === 0,
      osEnabled: (effectivePortB & 0x01) !== 0,
      floatingPointEnabled: (effectivePortB & 0x01) !== 0,
      selfTestEnabled: (effectivePortB & 0x80) === 0,
      basicRomLoaded: !!mediaState.basicRomLoaded,
      osRomLoaded: !!mediaState.osRomLoaded,
      floatingPointRomLoaded: !!mediaState.floatingPointRomLoaded,
      selfTestRomLoaded: !!mediaState.selfTestRomLoaded,
    };
  }

  function getProtectedXexRegions(mediaState, portB) {
    const bankState = createPredictedBankState(mediaState, portB | 0);
    const regions = [
      {
        kind: "boot_loader_reserved",
        name: "XEX boot loader",
        start: XEX_BOOT_LOADER_RESERVED_START,
        end: XEX_BOOT_LOADER_RESERVED_END,
        length: XEX_BOOT_LOADER_RESERVED_END - XEX_BOOT_LOADER_RESERVED_START + 1,
        protected: true,
      },
    ];
    if (bankState.selfTestEnabled && bankState.selfTestRomLoaded) {
      regions.push({
        kind: "self_test_rom",
        name: "Self-test ROM",
        start: 0x5000,
        end: 0x57ff,
        length: 0x0800,
        romBacked: true,
      });
    }
    if (bankState.basicEnabled && bankState.basicRomLoaded) {
      regions.push({
        kind: "basic_rom",
        name: "BASIC ROM",
        start: 0xa000,
        end: 0xbfff,
        length: 0x2000,
        romBacked: true,
      });
    }
    if (bankState.osEnabled && bankState.osRomLoaded) {
      regions.push({
        kind: "os_rom",
        name: "OS ROM",
        start: 0xc000,
        end: 0xcfff,
        length: 0x1000,
        romBacked: true,
      });
    }
    if (bankState.floatingPointEnabled && bankState.floatingPointRomLoaded) {
      regions.push({
        kind: "floating_point_rom",
        name: "Floating-point ROM",
        start: 0xd800,
        end: 0xffff,
        length: 0x2800,
        romBacked: true,
      });
    }
    return {
      portB: bankState.portB,
      bankState: bankState,
      regions: regions,
    };
  }

  function getBlockedXexWriteRegion(mediaState, portB, address) {
    const addr = address & 0xffff;
    const effectivePortB = sanitizePortB(portB | 0);

    if (
      addr >= XEX_BOOT_LOADER_RESERVED_START &&
      addr <= XEX_BOOT_LOADER_RESERVED_END
    ) {
      return {
        kind: "boot_loader_reserved",
        name: "XEX boot loader",
        start: XEX_BOOT_LOADER_RESERVED_START,
        end: XEX_BOOT_LOADER_RESERVED_END,
        length:
          XEX_BOOT_LOADER_RESERVED_END - XEX_BOOT_LOADER_RESERVED_START + 1,
        protected: true,
      };
    }

    if (
      addr >= 0x5000 &&
      addr <= 0x57ff &&
      (effectivePortB & 0x80) === 0 &&
      mediaState.selfTestRomLoaded
    ) {
      return {
        kind: "self_test_rom",
        name: "Self-test ROM",
        start: 0x5000,
        end: 0x57ff,
        length: 0x0800,
        romBacked: true,
      };
    }

    if (
      addr >= 0xa000 &&
      addr <= 0xbfff &&
      (effectivePortB & 0x02) === 0 &&
      mediaState.basicRomLoaded
    ) {
      return {
        kind: "basic_rom",
        name: "BASIC ROM",
        start: 0xa000,
        end: 0xbfff,
        length: 0x2000,
        romBacked: true,
      };
    }

    if (
      addr >= 0xc000 &&
      addr <= 0xcfff &&
      (effectivePortB & 0x01) !== 0 &&
      mediaState.osRomLoaded
    ) {
      return {
        kind: "os_rom",
        name: "OS ROM",
        start: 0xc000,
        end: 0xcfff,
        length: 0x1000,
        romBacked: true,
      };
    }

    if (
      addr >= 0xd800 &&
      addr <= 0xffff &&
      (effectivePortB & 0x01) !== 0 &&
      mediaState.floatingPointRomLoaded
    ) {
      return {
        kind: "floating_point_rom",
        name: "Floating-point ROM",
        start: 0xd800,
        end: 0xffff,
        length: 0x2800,
        romBacked: true,
      };
    }

    return null;
  }

  // Trace loaded INIT code for STA $D301 preceded by LDA #imm.
  // Uses only bytes already loaded so future segments cannot affect preflight.
  // Returns the immediate value (future portB) if found, or null if not determinable.
  function tracePortBFromInitCode(loadedRam, loadedMask, initAddr) {
    if (typeof initAddr !== "number" || initAddr <= 0 || initAddr > 0xffff) return null;
    if (!loadedRam || !loadedMask) return null;

    const scanLimit = 256;
    for (let k = 0; k < scanLimit; k++) {
      const pc = (initAddr + k) & 0xffff;
      const pc1 = (pc + 1) & 0xffff;
      const pc2 = (pc + 2) & 0xffff;
      if (!loadedMask[pc] || !loadedMask[pc1] || !loadedMask[pc2]) return null;
      if (
        loadedRam[pc] === 0x8d &&
        loadedRam[pc1] === 0x01 &&
        loadedRam[pc2] === 0xd3
      ) {
        // STA $D301 stores register A, so only LDA #imm is a valid source.
        for (let back = 1; back <= 16; back++) {
          const prev = (pc - back) & 0xffff;
          const prev1 = (prev + 1) & 0xffff;
          if (!loadedMask[prev] || !loadedMask[prev1]) continue;
          if (loadedRam[prev] === 0xa9) {
            return loadedRam[prev1] & 0xff;
          }
        }
        return null;
      }
    }
    return null;
  }

  function collectBlockedXexWrites(segments, mediaState, initialPortB) {
    const overlaps = [];
    let currentPortB = sanitizePortB(initialPortB | 0);
    let currentInitAddrLo = 0;
    let currentInitAddrHi = 0;
    const loadedRam = new Uint8Array(0x10000);
    const loadedMask = new Uint8Array(0x10000);

    for (let i = 0; i < segments.length; i++) {
      const segment = segments[i];
      const bytes = segment && segment.data instanceof Uint8Array ? segment.data : null;
      let activeOverlap = null;
      let initAddrChanged = false;

      for (let offset = 0; offset < segment.length; offset++) {
        const addr = (segment.start + offset) & 0xffff;
        const region = getBlockedXexWriteRegion(mediaState, currentPortB, addr);

        if (region) {
          if (
            activeOverlap &&
            activeOverlap.regionKind === String(region.kind || "") &&
            activeOverlap.overlapEnd + 1 === addr
          ) {
            activeOverlap.overlapEnd = addr;
            activeOverlap.overlapLength =
              ((activeOverlap.overlapEnd - activeOverlap.overlapStart + 1) | 0) >>> 0;
          } else {
            activeOverlap = {
              segmentIndex: segment.index | 0,
              segmentStart: segment.start & 0xffff,
              segmentEnd: segment.end & 0xffff,
              regionKind: String(region.kind || ""),
              regionName: String(region.name || ""),
              regionStart: region.start & 0xffff,
              regionEnd: region.end & 0xffff,
              overlapStart: addr & 0xffff,
              overlapEnd: addr & 0xffff,
              overlapLength: 1,
              protected: !!region.protected,
              romBacked: !!region.romBacked,
            };
            overlaps.push(activeOverlap);
          }
        } else {
          activeOverlap = null;
        }

        if (addr === 0xd301 && bytes && offset < bytes.length) {
          currentPortB = sanitizePortB(bytes[offset] | 0);
        }
        if (bytes && offset < bytes.length) {
          loadedRam[addr] = bytes[offset] & 0xff;
          loadedMask[addr] = 1;
        }
        if (addr === 0x02e2 && bytes && offset < bytes.length) {
          currentInitAddrLo = bytes[offset] & 0xff;
          initAddrChanged = true;
        }
        if (addr === 0x02e3 && bytes && offset < bytes.length) {
          currentInitAddrHi = bytes[offset] & 0xff;
          initAddrChanged = true;
        }
      }

      // Simulate INITAD call after the segment loads, as the XEX boot loader does.
      // This allows INIT code (e.g., disabling BASIC via STA $D301) to affect
      // portB for subsequent segment overlap checks.
      if (initAddrChanged) {
        const initAddr = (currentInitAddrLo & 0xff) | ((currentInitAddrHi & 0xff) << 8);
        if (initAddr > 0) {
          const newPortB = tracePortBFromInitCode(loadedRam, loadedMask, initAddr);
          if (newPortB !== null) currentPortB = sanitizePortB(newPortB);
        }
        // Boot loader clears INITAD after calling it.
        currentInitAddrLo = 0;
        currentInitAddrHi = 0;
      }
    }

    return overlaps;
  }

  function preflightXex(xexBytes, options) {
    const opts = options || {};
    const normalized = normalizeXex(xexBytes);
    const portBInfo = getProtectedXexRegions(
      opts.mediaState || {},
      opts.portB !== undefined && opts.portB !== null ? opts.portB : 0xff,
    );
    const report = {
      ok: false,
      phase: "xex_preflight_failed",
      code: "",
      message: "",
      byteLength: xexBytes.length | 0,
      normalizedByteLength: 0,
      segmentCount: 0,
      segments: [],
      loaderRange: {
        start: XEX_BOOT_LOADER_RESERVED_START,
        end: XEX_BOOT_LOADER_RESERVED_END,
        length: XEX_BOOT_LOADER_RESERVED_END - XEX_BOOT_LOADER_RESERVED_START + 1,
      },
      bufferAddress: null,
      bufferRange: null,
      protectedRegions: portBInfo.regions.map(cloneRange),
      overlaps: [],
      runAddress: null,
      initAddress: null,
      portB: portBInfo.portB & 0xff,
      bankState: portBInfo.bankState,
    };

    if (!normalized.ok) {
      report.code = normalized.code;
      report.message = normalized.message;
      return report;
    }

    report.normalizedByteLength = normalized.normalizedXex.length | 0;
    report.segmentCount = normalized.segments.length | 0;
    report.segments = normalized.segments.map(function (segment) {
      return {
        index: segment.index | 0,
        start: segment.start & 0xffff,
        end: segment.end & 0xffff,
        length: segment.length >>> 0,
      };
    });
    report.runAddress =
      typeof normalized.runAddress === "number" ? normalized.runAddress & 0xffff : null;
    report.initAddress =
      typeof normalized.initAddress === "number" ? normalized.initAddress & 0xffff : null;
    report.overlaps = collectBlockedXexWrites(
      normalized.segments,
      opts.mediaState || {},
      portBInfo.portB,
    );
    if (report.overlaps.length) {
      const firstOverlap = report.overlaps[0];
      report.code =
        firstOverlap.regionKind === "boot_loader_reserved"
          ? "xex_loader_overlap"
          : "xex_protected_memory_overlap";
      report.message =
        "XEX segment $" +
        firstOverlap.segmentStart.toString(16).toUpperCase().padStart(4, "0") +
        "-$" +
        firstOverlap.segmentEnd.toString(16).toUpperCase().padStart(4, "0") +
        " overlaps " +
        firstOverlap.regionName;
      return report;
    }

    const bufferAddress = chooseXexBootBuffer(normalized.normalizedXex);
    if (bufferAddress < 0) {
      report.code = "xex_boot_buffer_unavailable";
      report.message = "XEX boot loader could not reserve a safe boot buffer";
      return report;
    }

    report.ok = true;
    report.phase = "xex_preflight_passed";
    report.code = "xex_preflight_passed";
    report.message = "XEX preflight passed";
    report.bufferAddress = bufferAddress & 0xffff;
    report.bufferRange = {
      start: bufferAddress & 0xffff,
      end: (bufferAddress + 0x7f) & 0xffff,
      length: 0x80,
    };
    report.normalizedXex = normalized.normalizedXex;
    return report;
  }

  function xexToAtr(preflight) {
    if (!preflight || !preflight.ok || !(preflight.normalizedXex instanceof Uint8Array))
      {return null;}
    const normalizedXex = preflight.normalizedXex;
    const bootLoader = buildXexBootLoader(preflight.bufferAddress | 0);

    const normalizedSize = normalizedXex.length;
    const dataSectors = ((normalizedSize + (ATR_SECTOR_SIZE - 1)) / ATR_SECTOR_SIZE) | 0;
    const totalSize = ATR_HEADER_SIZE + ATR_BOOT_LOADER_SIZE + dataSectors * ATR_SECTOR_SIZE;
    const paragraphs = ((totalSize - ATR_HEADER_SIZE) / 16) | 0;
    const atr = new Uint8Array(totalSize);

    // ATR header
    atr[0] = 0x96;
    atr[1] = 0x02;
    atr[2] = paragraphs & 0xff;
    atr[3] = (paragraphs >> 8) & 0xff;
    atr[4] = ATR_SECTOR_SIZE; // sector size 128
    atr[5] = 0x00;
    atr[6] = (paragraphs >> 16) & 0xff;
    atr[7] = (paragraphs >> 24) & 0xff;

    // Boot loader into sectors 1-3.
    for (let i = 0; i < bootLoader.length; i++) {
      atr[ATR_HEADER_SIZE + i] = bootLoader[i];
    }

    // XEX data into sectors 4+.
    atr.set(normalizedXex, ATR_DATA_OFFSET);

    return atr;
  }

  function createApi(cfg) {
    const CPU = cfg.CPU;
    const CYCLE_NEVER = cfg.CYCLE_NEVER;
    const IO_PORTB = cfg.IO_PORTB;
    const DEFAULT_PORTB =
      typeof cfg.DEFAULT_PORTB === "number" ? sanitizePortB(cfg.DEFAULT_PORTB) : 0xff;
    const DEVICE_SLOT_COUNT = 8;
    const NO_IMAGE_MOUNTED = -1;

    function createRuntime(opts) {
      const machine = opts.machine;
      const video = opts.video;
      const ioCycleTimedEvent = opts.ioCycleTimedEvent;
      const makeIoData = opts.makeIoData;
      const cycleTimedEventUpdate = opts.cycleTimedEventUpdate;
      const initHardwareDefaults = opts.initHardwareDefaults;
      const installIoHandlers = opts.installIoHandlers;
      const ioAccess = opts.ioAccess;
      const getOptionOnStart = opts.getOptionOnStart;
      const getSioTurbo = opts.getSioTurbo;
      const getTurbo = opts.getTurbo;
      const pokeyAudioResetState = opts.pokeyAudioResetState;
      const pokeyAudioSetTurbo = opts.pokeyAudioSetTurbo;
      // Extended memory and the ROM mapping rules live with port B in io.js.
      const createExtendedMemory = opts.createExtendedMemory;
      const basicRomMapped = opts.basicRomMapped;
      const selfTestRomMapped = opts.selfTestRomMapped;
      const refreshAnticWindow = opts.refreshAnticWindow;
      let memoryWriteHook = null;

      function makeDefaultDeviceSlots() {
        const slots = new Int16Array(DEVICE_SLOT_COUNT);
        for (let i = 0; i < DEVICE_SLOT_COUNT; i++) slots[i] = NO_IMAGE_MOUNTED;
        return slots;
      }

      function normalizeDeviceSlotIndex(deviceSlotIndex) {
        const deviceSlot = deviceSlotIndex | 0;
        if (deviceSlot < 0 || deviceSlot >= DEVICE_SLOT_COUNT) {
          throw new Error("Device slot out of range: " + deviceSlot);
        }
        return deviceSlot;
      }

      function clearLegacyDisk1Fields(target) {
        if (!target) return;
        delete target.disk1;
        delete target.disk1Size;
        delete target.disk1Name;
      }

      function migrateLegacyDisk1(source, media) {
        if (!source || !source.disk1 || !source.disk1.length) return false;
        if (media.diskImages.length > 0) return false;
        const legacyBytes = source.disk1;
        const image = createDiskImage(legacyBytes, source.disk1Name || "disk.atr");
        const legacySize = source.disk1Size | 0;
        if (legacySize > 0 && legacySize <= legacyBytes.length)
          {image.size = legacySize;}
        const imageIndex = media.diskImages.length | 0;
        media.diskImages.push(image);
        if ((media.deviceSlots[0] | 0) === NO_IMAGE_MOUNTED) {
          media.deviceSlots[0] = imageIndex;
        }
        return true;
      }

      function getMediaState() {
        const media = machine.media || (machine.media = {});
        if (
          !(media.deviceSlots instanceof Int16Array) ||
          media.deviceSlots.length !== DEVICE_SLOT_COUNT
        )
          {media.deviceSlots = makeDefaultDeviceSlots();}
        if (!Array.isArray(media.diskImages)) media.diskImages = [];

        // One-time compatibility migration from legacy disk1 fields.
        let migrated = migrateLegacyDisk1(media, media);
        if (
          !migrated &&
          machine.ctx &&
          machine.ctx.ioData &&
          machine.ctx.ioData !== media
        ) {
          migrated = migrateLegacyDisk1(machine.ctx.ioData, media);
        }
        // Always drop legacy fields after optional migration to avoid stale state.
        clearLegacyDisk1Fields(media);
        if (machine.ctx && machine.ctx.ioData)
          {clearLegacyDisk1Fields(machine.ctx.ioData);}
        return media;
      }

      function getDiskImageByIndex(imageIndex) {
        const media = getMediaState();
        const idx = imageIndex | 0;
        if (idx < 0 || idx >= media.diskImages.length) return null;
        const image = media.diskImages[idx];
        if (!image || !image.bytes) return null;
        return image;
      }

      function isValidImageIndex(imageIndex) {
        if (imageIndex === null || imageIndex === undefined) return false;
        return !!getDiskImageByIndex(imageIndex);
      }

      function storeDiskImage(media, bytes, name, preferredIndex) {
        const image = createDiskImage(bytes, name || "disk.atr");
        if (isValidImageIndex(preferredIndex)) {
          const preferred = preferredIndex | 0;
          media.diskImages[preferred] = image;
          return preferred;
        }
        const imageIndex = media.diskImages.length | 0;
        media.diskImages.push(image);
        return imageIndex;
      }

      function copyMediaToIoData() {
        const io = machine.ctx.ioData;
        const media = getMediaState();
        io.deviceSlots = media.deviceSlots;
        io.diskImages = media.diskImages;
        io.basicRom = media.basicRom;
        io.osRom = media.osRom;
        io.selfTestRom = media.selfTestRom;
        io.floatingPointRom = media.floatingPointRom;
      }

      function createDiskImage(bytes, name) {
        return {
          id: Date.now() + ":" + Math.random().toString(16).slice(2),
          name: name || "disk.atr",
          bytes: bytes,
          size: bytes.length | 0,
          writable: true,
        };
      }

      function getMediaStateForXex() {
        const media = getMediaState();
        return {
          basicRomLoaded: !!media.basicRom,
          osRomLoaded: !!media.osRom,
          floatingPointRomLoaded: !!media.floatingPointRom,
          selfTestRomLoaded: !!media.selfTestRom,
        };
      }

      function normalizeXexPortBOverride(options) {
        const optionOnStart = !!getOptionOnStart();
        if (!options || typeof options !== "object") {
          return optionOnStart
            ? sanitizePortB(DEFAULT_PORTB | 0x02)
            : DEFAULT_PORTB;
        }
        if (options.portB !== undefined && options.portB !== null) {
          return sanitizePortB(options.portB | 0);
        }
        if (
          options.resetOptions &&
          typeof options.resetOptions === "object" &&
          options.resetOptions.portB !== undefined &&
          options.resetOptions.portB !== null
        ) {
          return sanitizePortB(options.resetOptions.portB | 0);
        }
        return optionOnStart
          ? sanitizePortB(DEFAULT_PORTB | 0x02)
          : DEFAULT_PORTB;
      }

      function prepareDiskBytesForMount(bytes, name, options) {
        const result = {
          format: isXexFile(name) ? "xex" : "atr",
          sourceByteLength: bytes.length | 0,
          mountedByteLength: bytes.length | 0,
          bytes: bytes,
          xexPreflight: null,
        };
        if (!isXexFile(name)) return result;
        const preflight = preflightXex(bytes, {
          mediaState: getMediaStateForXex(),
          portB: normalizeXexPortBOverride(options),
        });
        result.xexPreflight = cloneXexPreflightReport(preflight);
        if (!preflight.ok) throw makeXexError(preflight, name || "");
        const converted = xexToAtr(preflight);
        if (!converted) throw makeXexError(preflight, name || "");
        result.bytes = converted;
        result.mountedByteLength = converted.length | 0;
        return result;
      }

      function loadDiskToDeviceSlotDetailed(
        arrayBuffer,
        name,
        deviceSlotIndex,
        options,
      ) {
        const media = getMediaState();
        const deviceSlot = normalizeDeviceSlotIndex(deviceSlotIndex);
        const deviceImageIndex = media.deviceSlots[deviceSlot] | 0;
        const preferredImageIndex = isValidImageIndex(deviceImageIndex)
          ? deviceImageIndex
          : NO_IMAGE_MOUNTED;
        const prepared = prepareDiskBytesForMount(
          new Uint8Array(arrayBuffer),
          name,
          options || null,
        );
        const imageIndex = storeDiskImage(
          media,
          prepared.bytes,
          name,
          preferredImageIndex,
        );
        media.deviceSlots[deviceSlot] = imageIndex;
        copyMediaToIoData();
        return {
          imageIndex: imageIndex,
          deviceSlot: deviceSlot,
          format: prepared.format,
          sourceByteLength: prepared.sourceByteLength | 0,
          mountedByteLength: prepared.mountedByteLength | 0,
          xexPreflight: prepared.xexPreflight,
        };
      }

      function setupMemoryMap() {
        const ctx = machine.ctx;
        const ram = ctx.ram;
        const sram = ctx.sram;
        const io = ctx.ioData;
        const portB = sram[IO_PORTB] & 0xff;

        function traceCopy(startAddr, source) {
          if (!ctx || typeof ctx.memoryWriteHook !== "function") return;
          const bytes = source instanceof Uint8Array ? source : new Uint8Array(source || 0);
          for (let i = 0; i < bytes.length; i++) {
            const addr = (startAddr + i) & 0xffff;
            try {
              ctx.memoryWriteHook(
                addr,
                bytes[i] & 0xff,
                ctx.cycleCounter >>> 0,
                ctx.instructionCounter >>> 0,
                ctx.currentInstructionPc & 0xffff,
                ctx.currentOpcode & 0xff,
                ctx,
              );
            } catch {
              // ignore hook errors
            }
          }
        }

        // Mirror the C setup: I/O is ROM-mapped and overridden per-register.
        CPU.setRom(ctx, 0xd000, 0xd7ff);

        // The ROM mapping follows the port B pins. Where a ROM is off, ram
        // already holds the RAM (the shadow copy in sram may be stale).

        // BASIC: bit1=0 => enabled (ROM), bit1=1 => disabled (RAM)
        if (!basicRomMapped(io, portB)) {
          CPU.setRam(ctx, 0xa000, 0xbfff);
        } else {
          CPU.setRom(ctx, 0xa000, 0xbfff);
          if (io.basicRom) {
            ram.set(io.basicRom, 0xa000);
            traceCopy(0xa000, io.basicRom);
          }
        }

        // OS/FP ROM: bit0=1 => enabled (ROM), bit0=0 => disabled (RAM)
        if (portB & 0x01) {
          CPU.setRom(ctx, 0xc000, 0xcfff);
          if (io.osRom) {
            ram.set(io.osRom, 0xc000);
            traceCopy(0xc000, io.osRom);
          }
          CPU.setRom(ctx, 0xd800, 0xffff);
          if (io.floatingPointRom) {
            ram.set(io.floatingPointRom, 0xd800);
            traceCopy(0xd800, io.floatingPointRom);
          }
        } else {
          CPU.setRam(ctx, 0xc000, 0xcfff);
          CPU.setRam(ctx, 0xd800, 0xffff);
        }

        // Self-test: bit7=0 => enabled (ROM) while the OS ROM is enabled too.
        if (!selfTestRomMapped(io, portB)) {
          CPU.setRam(ctx, 0x5000, 0x57ff);
        } else {
          CPU.setRom(ctx, 0x5000, 0x57ff);
          if (io.selfTestRom) {
            ram.set(io.selfTestRom, 0x5000);
            traceCopy(0x5000, io.selfTestRom);
          }
        }

        // I/O overrides must come after ROM mapping.
        installIoHandlers(ctx, ioAccess);
      }

      function applyResetOverrides(options) {
        if (!options || typeof options !== "object") return;
        if (options.portB !== undefined && options.portB !== null) {
          const portB = sanitizePortB(options.portB | 0);
          machine.ctx.ram[IO_PORTB] = portB;
          machine.ctx.sram[IO_PORTB] = portB;
          machine.ctx.ioData.valuePortB = 0xff;
          machine.ctx.ioData.outputPortB = portB;
        }
      }

      // Power cycle: RAM starts cleared as at emulator start, so the OS
      // always takes the cold-start path and boots the mounted media.
      function hardReset(options) {
        getMediaState();
        machine.ctx.ram.fill(0);
        machine.ctx.sram.fill(0);
        machine.ctx.cycleCounter = 0;
        machine.ctx.stallCycleCounter = 0;
        machine.ctx.nmiPending = 0;
        machine.ctx.irqPending = 0;
        machine.ctx.ioData = makeIoData(video);
        machine.ctx.ioData.optionOnStart = !!getOptionOnStart();
        machine.ctx.ioData.sioTurbo = !!getSioTurbo();
        machine.ctx.ioData.extendedMemory = createExtendedMemory(machine.memoryExpansion);
        copyMediaToIoData();
        machine.ctx.ioData.pokeyAudio = machine.audioState;
        machine.ctx.ioCycleTimedEventFunction = ioCycleTimedEvent;
        cycleTimedEventUpdate(machine.ctx);
        initHardwareDefaults(machine.ctx);
        applyResetOverrides(options);
        installIoHandlers(machine.ctx, ioAccess);
        setupMemoryMap();
        refreshAnticWindow(machine.ctx);
        CPU.reset(machine.ctx);
        if (machine.audioState) {
          const turbo = !!getTurbo();
          pokeyAudioResetState(machine.audioState);
          pokeyAudioSetTurbo(machine.audioState, turbo);
          machine.audioTurbo = turbo;
        }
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
      }

      function loadOsRom(arrayBuffer) {
        const media = getMediaState();
        const bytes = new Uint8Array(arrayBuffer);
        if (bytes.length !== 0x4000) {
          throw new Error(
            "ATARIXL.ROM must be 16KB (0x4000), got " + bytes.length,
          );
        }
        // Layout matches AtariIoOpen():
        // 0x0000-0x0FFF => $C000-$CFFF
        // 0x1000-0x17FF => self-test => $5000-$57FF (if enabled)
        // 0x1800-0x3FFF => floating point => $D800-$FFFF
        media.osRom = new Uint8Array(bytes.subarray(0x0000, 0x1000));
        media.selfTestRom = new Uint8Array(
          bytes.subarray(0x1000, 0x1800),
        );
        media.floatingPointRom = new Uint8Array(
          bytes.subarray(0x1800, 0x4000),
        );
        machine.ctx.ioData.osRom = media.osRom;
        machine.ctx.ioData.selfTestRom = media.selfTestRom;
        machine.ctx.ioData.floatingPointRom = media.floatingPointRom;
        machine.osRomLoaded = true;
        setupMemoryMap();
      }

      function loadBasicRom(arrayBuffer) {
        const media = getMediaState();
        const bytes = new Uint8Array(arrayBuffer);
        if (bytes.length !== 0x2000) {
          throw new Error(
            "ATARIBAS.ROM must be 8KB (0x2000), got " + bytes.length,
          );
        }
        media.basicRom = new Uint8Array(bytes);
        machine.ctx.ioData.basicRom = media.basicRom;
        machine.basicRomLoaded = true;
        setupMemoryMap();
      }

      function loadDiskToDeviceSlot(arrayBuffer, name, deviceSlotIndex) {
        return loadDiskToDeviceSlotDetailed(
          arrayBuffer,
          name,
          deviceSlotIndex,
          null,
        ).imageIndex;
      }

      function mountImageToDeviceSlot(imageIndex, deviceSlotIndex) {
        const media = getMediaState();
        const deviceSlot = normalizeDeviceSlotIndex(deviceSlotIndex);
        const idx = imageIndex | 0;
        if (idx === NO_IMAGE_MOUNTED) {
          media.deviceSlots[deviceSlot] = NO_IMAGE_MOUNTED;
          copyMediaToIoData();
          return;
        }
        const image = getDiskImageByIndex(idx);
        if (!image) throw new Error("Disk image index out of range: " + idx);
        media.deviceSlots[deviceSlot] = idx;
        copyMediaToIoData();
      }

      function unmountDeviceSlot(deviceSlotIndex) {
        const media = getMediaState();
        const deviceSlot = normalizeDeviceSlotIndex(deviceSlotIndex);
        media.deviceSlots[deviceSlot] = NO_IMAGE_MOUNTED;
        copyMediaToIoData();
      }

      function getMountedDiskForDeviceSlot(deviceSlotIndex) {
        const media = getMediaState();
        const deviceSlot = normalizeDeviceSlotIndex(deviceSlotIndex);
        const imageIndex = media.deviceSlots[deviceSlot] | 0;
        if (imageIndex === NO_IMAGE_MOUNTED) return null;
        const image = getDiskImageByIndex(imageIndex);
        if (!image) return null;
        return {
          deviceSlot: deviceSlot,
          imageIndex: imageIndex,
          name: image.name || "disk.atr",
          size: image.size | 0 || image.bytes.length | 0,
          writable: image.writable !== false,
        };
      }

      function hasMountedDiskForDeviceSlot(deviceSlotIndex) {
        return !!getMountedDiskForDeviceSlot(deviceSlotIndex);
      }

      function readMemory(address) {
        const addr = (address | 0) & 0xffff;
        return machine.ctx.ram[addr] & 0xff;
      }

      function readRange(startAddress, length) {
        const start = (startAddress | 0) & 0xffff;
        const size = length | 0;
        if (size <= 0) return new Uint8Array(0);
        const out = new Uint8Array(size);
        const ram = machine.ctx.ram;
        for (let i = 0; i < size; i++) {
          out[i] = ram[(start + i) & 0xffff] & 0xff;
        }
        return out;
      }

      function writeMemory(address, value) {
        const addr = (address | 0) & 0xffff;
        const next = value & 0xff;
        machine.ctx.ram[addr] = next;
        if (memoryWriteHook) {
          try {
            memoryWriteHook(
              addr,
              next,
              machine.ctx.cycleCounter >>> 0,
              machine.ctx.instructionCounter >>> 0,
            );
          } catch {
            // ignore hook errors
          }
        }
        return next;
      }

      function setMemoryWriteHook(fn) {
        memoryWriteHook = typeof fn === "function" ? fn : null;
      }

      function writeRange(startAddress, data) {
        const start = (startAddress | 0) & 0xffff;
        const bytes = data instanceof Uint8Array ? data : new Uint8Array(data || 0);
        const size = bytes.length | 0;
        const ram = machine.ctx.ram;
        for (let i = 0; i < size; i++) {
          ram[(start + i) & 0xffff] = bytes[i] & 0xff;
        }
        return size;
      }

      function getBankState() {
        const media = getMediaState();
        const portB = machine.ctx.sram[IO_PORTB] & 0xff;
        const io = machine.ctx.ioData;
        return {
          portB: portB,
          basicEnabled: basicRomMapped(io, portB),
          osEnabled: (portB & 0x01) !== 0,
          floatingPointEnabled: (portB & 0x01) !== 0,
          selfTestEnabled: selfTestRomMapped(io, portB),
          memoryExpansion: io.extendedMemory ? io.extendedMemory.profile : "none",
          basicRomLoaded: !!media.basicRom,
          osRomLoaded: !!media.osRom,
          floatingPointRomLoaded: !!media.floatingPointRom,
          selfTestRomLoaded: !!media.selfTestRom,
        };
      }

      function copyBytesTo(target, source) {
        target.fill(0);
        if (!source) return;
        const bytes = source instanceof Uint8Array ? source : new Uint8Array(source);
        target.set(bytes.subarray(0, target.length), 0);
      }

      function cloneIoDataState(io) {
        return {
          video: io && io.video
            ? {
                currentDisplayLine: io.video.currentDisplayLine | 0,
              }
            : null,
          displayListFetchCycle: io.displayListFetchCycle,
          clock: io.clock,
          inDrawLine: !!io.inDrawLine,
          dliCycle: io.dliCycle,
          vbiCycle: io.vbiCycle,
          serialOutputNeedDataCycle: io.serialOutputNeedDataCycle,
          serialOutputTransmissionDoneCycle: io.serialOutputTransmissionDoneCycle,
          serialInputDataReadyCycle: io.serialInputDataReadyCycle,
          timer1Cycle: io.timer1Cycle,
          timer2Cycle: io.timer2Cycle,
          timer4Cycle: io.timer4Cycle,
          valuePortA: io.valuePortA | 0,
          valuePortB: io.valuePortB | 0,
          outputPortB: io.outputPortB | 0,
          sioBuffer: new Uint8Array(io.sioBuffer || 0),
          sioOutIndex: io.sioOutIndex | 0,
          sioOutPhase: io.sioOutPhase | 0,
          sioDataIndex: io.sioDataIndex | 0,
          sioPendingDevice: io.sioPendingDevice | 0,
          sioPendingCmd: io.sioPendingCmd | 0,
          sioPendingSector: io.sioPendingSector | 0,
          sioPendingBytes: io.sioPendingBytes | 0,
          sioInIndex: io.sioInIndex | 0,
          sioInSize: io.sioInSize | 0,
          sioInNextCycle: io.sioInNextCycle,
          pokeyLfsr17: io.pokeyLfsr17 | 0,
          pokeyLfsr9: io.pokeyLfsr9 | 0,
          pokeyLfsr17LastCycle: io.pokeyLfsr17LastCycle,
          pokeyPotValues: new Uint8Array(io.pokeyPotValues || 0),
          pokeyPotLatched: new Uint8Array(io.pokeyPotLatched || 0),
          pokeyPotScanLastCycle: io.pokeyPotScanLastCycle,
          pokeyPotScanTerminalCycle: io.pokeyPotScanTerminalCycle,
          pokeyPotCounter: io.pokeyPotCounter | 0,
          pokeyPotScanActive: !!io.pokeyPotScanActive,
          trigPhysical: new Uint8Array(io.trigPhysical || 0),
          trigLatched: new Uint8Array(io.trigLatched || 0),
          currentDisplayListCommand: io.currentDisplayListCommand | 0,
          nextDisplayListLine: io.nextDisplayListLine | 0,
          displayListAddress: io.displayListAddress | 0,
          rowDisplayMemoryAddress: io.rowDisplayMemoryAddress | 0,
          displayMemoryAddress: io.displayMemoryAddress | 0,
          firstRowScanline: !!io.firstRowScanline,
          modeLineRowCounter: io.modeLineRowCounter | 0,
          modeLineEndRow: io.modeLineEndRow | 0,
          modeLineScrollExit: !!io.modeLineScrollExit,
          modeLineExitDli: !!io.modeLineExitDli,
          modeLineEndsThisLine: !!io.modeLineEndsThisLine,
          nmiTiming: io.nmiTiming
            ? {
                enabledByCycle7: io.nmiTiming.enabledByCycle7 | 0,
                enabledByCycle8: io.nmiTiming.enabledByCycle8 | 0,
                enabledOnCycle7Mask: io.nmiTiming.enabledOnCycle7Mask | 0,
              }
            : null,
          chbaseTiming: io.chbaseTiming
            ? {
                rawValue: io.chbaseTiming.rawValue | 0,
                activeValue: io.chbaseTiming.activeValue | 0,
                pendingValue: io.chbaseTiming.pendingValue | 0,
                pendingClock: io.chbaseTiming.pendingClock | 0,
                initialized: !!io.chbaseTiming.initialized,
              }
            : null,
          drawLine: io.drawLine
            ? {
                displayMemoryAddress: io.drawLine.displayMemoryAddress | 0,
                bytesPerLine: io.drawLine.bytesPerLine | 0,
                destIndex: io.drawLine.destIndex | 0,
                playfieldDmaStealCount: io.drawLine.playfieldDmaStealCount | 0,
                refreshDmaPending: io.drawLine.refreshDmaPending | 0,
                displayListInstructionDmaPending:
                  io.drawLine.displayListInstructionDmaPending | 0,
                displayListAddressDmaRemaining:
                  io.drawLine.displayListAddressDmaRemaining | 0,
                playerMissileClockActive: !!io.drawLine.playerMissileClockActive,
                playerMissileInterleaved: !!io.drawLine.playerMissileInterleaved,
                pmgFirstVisibleSpan: !!io.drawLine.pmgFirstVisibleSpan,
                playerPmgShift: new Uint8Array(io.drawLine.playerPmgShift || 0),
                playerPmgState: new Uint8Array(io.drawLine.playerPmgState || 0),
                missilePmgShift: new Uint8Array(io.drawLine.missilePmgShift || 0),
                missilePmgState: new Uint8Array(io.drawLine.missilePmgState || 0),
                playfieldLineBuffer: new Uint8Array(io.drawLine.playfieldLineBuffer || 0),
                scheduledPlayfieldDma: new Uint8Array(io.drawLine.scheduledPlayfieldDma || 0),
              }
            : null,
          keyPressCounter: io.keyPressCounter | 0,
          optionOnStart: !!io.optionOnStart,
          sioTurbo: !!io.sioTurbo,
          extendedMemory: io.extendedMemory
            ? {
                profile: io.extendedMemory.profile,
                banks: new Uint8Array(io.extendedMemory.banks),
                mainWindow: new Uint8Array(io.extendedMemory.mainWindow),
              }
            : null,
        };
      }

      function createIoDataFromSnapshot(snapshot) {
        const state = snapshot && typeof snapshot === "object" ? snapshot : {};
        const io = makeIoData(video);
        if (state.video && typeof state.video === "object") {
          io.video.currentDisplayLine = state.video.currentDisplayLine | 0;
        }
        io.displayListFetchCycle = state.displayListFetchCycle;
        io.clock = state.clock;
        io.inDrawLine = !!state.inDrawLine;
        io.dliCycle = state.dliCycle;
        // Older snapshots predate vbiCycle; keep the makeIoData default then.
        if (state.vbiCycle !== undefined) io.vbiCycle = state.vbiCycle;
        io.serialOutputNeedDataCycle = state.serialOutputNeedDataCycle;
        io.serialOutputTransmissionDoneCycle = state.serialOutputTransmissionDoneCycle;
        io.serialInputDataReadyCycle = state.serialInputDataReadyCycle;
        io.timer1Cycle = state.timer1Cycle;
        io.timer2Cycle = state.timer2Cycle;
        io.timer4Cycle = state.timer4Cycle;
        io.valuePortA = state.valuePortA | 0;
        io.valuePortB = state.valuePortB | 0;
        // Older snapshots predate ORB; the port B pins (sram, restored
        // first) are the closest stand-in.
        io.outputPortB =
          state.outputPortB !== undefined
            ? state.outputPortB & 0xff
            : machine.ctx.sram[IO_PORTB] & 0xff;
        copyBytesTo(io.sioBuffer, state.sioBuffer);
        io.sioOutIndex = state.sioOutIndex | 0;
        io.sioOutPhase = state.sioOutPhase | 0;
        io.sioDataIndex = state.sioDataIndex | 0;
        io.sioPendingDevice = state.sioPendingDevice | 0;
        io.sioPendingCmd = state.sioPendingCmd | 0;
        io.sioPendingSector = state.sioPendingSector | 0;
        io.sioPendingBytes = state.sioPendingBytes | 0;
        io.sioInIndex = state.sioInIndex | 0;
        io.sioInSize = state.sioInSize | 0;
        // Older snapshots predate these fields; keep the makeIoData defaults.
        if (typeof state.sioInNextCycle === "number") {
          io.sioInNextCycle = state.sioInNextCycle;
        } else if (io.sioInSize > 0) {
          io.sioInNextCycle = io.serialInputDataReadyCycle;
        }
        if (state.pokeyLfsr9 !== undefined) io.pokeyLfsr9 = state.pokeyLfsr9 | 0;
        io.pokeyLfsr17 = state.pokeyLfsr17 | 0;
        io.pokeyLfsr17LastCycle = state.pokeyLfsr17LastCycle;
        copyBytesTo(io.pokeyPotValues, state.pokeyPotValues);
        copyBytesTo(io.pokeyPotLatched, state.pokeyPotLatched);
        const legacyPokeyPotScanStartCycle =
          typeof state.pokeyPotScanStartCycle === "number"
            ? state.pokeyPotScanStartCycle
            : 0;
        io.pokeyPotScanLastCycle =
          typeof state.pokeyPotScanLastCycle === "number"
            ? state.pokeyPotScanLastCycle
            : legacyPokeyPotScanStartCycle;
        io.pokeyPotScanTerminalCycle =
          typeof state.pokeyPotScanTerminalCycle === "number"
            ? state.pokeyPotScanTerminalCycle
            : CYCLE_NEVER;
        io.pokeyPotCounter = state.pokeyPotCounter | 0;
        io.pokeyPotScanActive = !!state.pokeyPotScanActive;
        copyBytesTo(io.trigPhysical, state.trigPhysical);
        copyBytesTo(io.trigLatched, state.trigLatched);
        io.currentDisplayListCommand = state.currentDisplayListCommand | 0;
        io.nextDisplayListLine = state.nextDisplayListLine | 0;
        io.displayListAddress = state.displayListAddress | 0;
        io.rowDisplayMemoryAddress = state.rowDisplayMemoryAddress | 0;
        io.displayMemoryAddress = state.displayMemoryAddress | 0;
        io.firstRowScanline = !!state.firstRowScanline;
        // Older snapshots predate the row-counter state; keep defaults then.
        if (state.modeLineRowCounter !== undefined) {
          io.modeLineRowCounter = state.modeLineRowCounter | 0;
          io.modeLineEndRow = state.modeLineEndRow | 0;
          io.modeLineScrollExit = !!state.modeLineScrollExit;
          io.modeLineExitDli = !!state.modeLineExitDli;
          io.modeLineEndsThisLine = !!state.modeLineEndsThisLine;
        }
        if (state.nmiTiming && typeof state.nmiTiming === "object") {
          io.nmiTiming.enabledByCycle7 = state.nmiTiming.enabledByCycle7 | 0;
          io.nmiTiming.enabledByCycle8 = state.nmiTiming.enabledByCycle8 | 0;
          io.nmiTiming.enabledOnCycle7Mask =
            state.nmiTiming.enabledOnCycle7Mask | 0;
        }
        if (state.chbaseTiming && typeof state.chbaseTiming === "object") {
          io.chbaseTiming.rawValue = state.chbaseTiming.rawValue | 0;
          io.chbaseTiming.activeValue = state.chbaseTiming.activeValue | 0;
          io.chbaseTiming.pendingValue = state.chbaseTiming.pendingValue | 0;
          io.chbaseTiming.pendingClock = state.chbaseTiming.pendingClock | 0;
          io.chbaseTiming.initialized = !!state.chbaseTiming.initialized;
        }
        if (state.drawLine && typeof state.drawLine === "object") {
          io.drawLine.displayMemoryAddress = state.drawLine.displayMemoryAddress | 0;
          io.drawLine.bytesPerLine = state.drawLine.bytesPerLine | 0;
          io.drawLine.destIndex = state.drawLine.destIndex | 0;
          io.drawLine.playfieldDmaStealCount =
            state.drawLine.playfieldDmaStealCount | 0;
          io.drawLine.refreshDmaPending =
            state.drawLine.refreshDmaPending | 0;
          io.drawLine.displayListInstructionDmaPending =
            state.drawLine.displayListInstructionDmaPending | 0;
          io.drawLine.displayListAddressDmaRemaining =
            state.drawLine.displayListAddressDmaRemaining | 0;
          io.drawLine.playerMissileClockActive = !!state.drawLine.playerMissileClockActive;
          io.drawLine.playerMissileInterleaved = !!state.drawLine.playerMissileInterleaved;
          io.drawLine.pmgFirstVisibleSpan = !!state.drawLine.pmgFirstVisibleSpan;
          if (state.drawLine.playerPmgShift) {
            io.drawLine.playerPmgShift = new Uint8Array(state.drawLine.playerPmgShift);
          }
          if (state.drawLine.playerPmgState) {
            io.drawLine.playerPmgState = new Uint8Array(state.drawLine.playerPmgState);
          }
          if (state.drawLine.missilePmgShift) {
            io.drawLine.missilePmgShift = new Uint8Array(state.drawLine.missilePmgShift);
          }
          if (state.drawLine.missilePmgState) {
            io.drawLine.missilePmgState = new Uint8Array(state.drawLine.missilePmgState);
          }
          copyBytesTo(io.drawLine.playfieldLineBuffer, state.drawLine.playfieldLineBuffer);
          copyBytesTo(io.drawLine.scheduledPlayfieldDma, state.drawLine.scheduledPlayfieldDma);
        }
        io.keyPressCounter = state.keyPressCounter | 0;
        io.optionOnStart = !!state.optionOnStart;
        io.sioTurbo = !!state.sioTurbo;
        if (state.extendedMemory && typeof state.extendedMemory === "object") {
          io.extendedMemory = createExtendedMemory(state.extendedMemory.profile);
          if (io.extendedMemory) {
            copyBytesTo(io.extendedMemory.banks, state.extendedMemory.banks);
            copyBytesTo(io.extendedMemory.mainWindow, state.extendedMemory.mainWindow);
          }
        }
        return io;
      }

      function cloneMediaState() {
        const media = getMediaState();
        return {
          deviceSlots: Array.from(media.deviceSlots || []),
          diskImages: media.diskImages.map(function (image) {
            return {
              id: image.id ? String(image.id) : "",
              name: image.name ? String(image.name) : "disk.atr",
              size: image.size | 0,
              writable: image.writable !== false,
              bytes: new Uint8Array(image.bytes || 0),
            };
          }),
          basicRom: media.basicRom ? new Uint8Array(media.basicRom) : null,
          osRom: media.osRom ? new Uint8Array(media.osRom) : null,
          selfTestRom: media.selfTestRom
            ? new Uint8Array(media.selfTestRom)
            : null,
          floatingPointRom: media.floatingPointRom
            ? new Uint8Array(media.floatingPointRom)
            : null,
        };
      }

      function restoreMediaState(snapshot) {
        const state = snapshot && typeof snapshot === "object" ? snapshot : {};
        const deviceSlots = makeDefaultDeviceSlots();
        const rawSlots = Array.isArray(state.deviceSlots) ? state.deviceSlots : [];
        for (let i = 0; i < deviceSlots.length && i < rawSlots.length; i++) {
          deviceSlots[i] = rawSlots[i] | 0;
        }
        const diskImages = [];
        const rawImages = Array.isArray(state.diskImages) ? state.diskImages : [];
        for (let i = 0; i < rawImages.length; i++) {
          const image = rawImages[i];
          if (!image || typeof image !== "object") continue;
          const bytes = image.bytes ? new Uint8Array(image.bytes) : new Uint8Array(0);
          diskImages.push({
            id: image.id ? String(image.id) : Date.now() + ":" + i,
            name: image.name ? String(image.name) : "disk.atr",
            bytes: bytes,
            size: image.size | 0 || bytes.length | 0,
            writable: image.writable !== false,
          });
        }
        machine.media = {
          deviceSlots: deviceSlots,
          diskImages: diskImages,
          basicRom: state.basicRom ? new Uint8Array(state.basicRom) : null,
          osRom: state.osRom ? new Uint8Array(state.osRom) : null,
          selfTestRom: state.selfTestRom ? new Uint8Array(state.selfTestRom) : null,
          floatingPointRom: state.floatingPointRom
            ? new Uint8Array(state.floatingPointRom)
            : null,
        };
      }

      function exportSnapshotState() {
        getMediaState();
        return {
          ram: new Uint8Array(machine.ctx.ram),
          sram: new Uint8Array(machine.ctx.sram),
          ioData: cloneIoDataState(machine.ctx.ioData),
          media: cloneMediaState(),
          osRomLoaded: !!machine.osRomLoaded,
          basicRomLoaded: !!machine.basicRomLoaded,
        };
      }

      function importSnapshotState(snapshot) {
        const state = snapshot && typeof snapshot === "object" ? snapshot : {};
        restoreMediaState(state.media);
        machine.osRomLoaded = !!state.osRomLoaded;
        machine.basicRomLoaded = !!state.basicRomLoaded;
        copyBytesTo(machine.ctx.ram, state.ram);
        copyBytesTo(machine.ctx.sram, state.sram);
        machine.ctx.ioData = createIoDataFromSnapshot(state.ioData);
        copyMediaToIoData();
        machine.ctx.ioCycleTimedEventFunction = ioCycleTimedEvent;
        machine.ctx.ioData.pokeyAudio = null;
        machine.ctx.accessFunctionOverride = null;
        machine.ctx.accessFunction = null;
        machine.ctx.accessAddress = 0;
        machine.ctx.accessMode = 0;
        machine.ctx.pageCrossed = 0;
        machine.ctx.breakRun = false;
        installIoHandlers(machine.ctx, ioAccess);
        setupMemoryMap();
        refreshAnticWindow(machine.ctx);
        // The snapshot's memory configuration stays on for later power cycles.
        machine.memoryExpansion = machine.ctx.ioData.extendedMemory
          ? machine.ctx.ioData.extendedMemory.profile
          : "none";
        cycleTimedEventUpdate(machine.ctx);
      }

      return {
        setupMemoryMap: setupMemoryMap,
        hardReset: hardReset,
        loadOsRom: loadOsRom,
        loadBasicRom: loadBasicRom,
        loadDiskToDeviceSlot: loadDiskToDeviceSlot,
        loadDiskToDeviceSlotDetailed: loadDiskToDeviceSlotDetailed,
        mountImageToDeviceSlot: mountImageToDeviceSlot,
        unmountDeviceSlot: unmountDeviceSlot,
        getMountedDiskForDeviceSlot: getMountedDiskForDeviceSlot,
        hasMountedDiskForDeviceSlot: hasMountedDiskForDeviceSlot,
        readMemory: readMemory,
        readRange: readRange,
        writeMemory: writeMemory,
        writeRange: writeRange,
        setMemoryWriteHook: setMemoryWriteHook,
        getBankState: getBankState,
        exportSnapshotState: exportSnapshotState,
        importSnapshotState: importSnapshotState,
      };
    }

    return {
      createRuntime: createRuntime,
    };
  }

  window.A8EMemory = {
    createApi: createApi,
  };
})();
