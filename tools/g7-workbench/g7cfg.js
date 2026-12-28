/* G7 Pro workbench config encoder: configStore (window.g7Bench.exportConfig())
 * -> firmware config blob v2, or v3 when a macro is defined
 * (impl/g7pro-fw/include/g7_remap.h, notes/18).
 * Works in the browser (window.G7Cfg) and in node (module.exports). */
(function (root) {
  'use strict';

  // Physical input id -> firmware G7_BTN_* (include/g7_input.h).
  const BTN = {
    DUP: 0, DDN: 1, DLT: 2, DRT: 3, LB: 4, RB: 5, LS: 6, RS: 7,
    A: 8, B: 9, X: 10, Y: 11, HOME: 12, VIEW: 13, MENU: 14, SHARE: 15,
    L4: 16, R4: 17, L5: 18, R5: 19, M: 20, LT: 21, RT: 22
  };
  const INPUTS = Object.keys(BTN);
  const ACT = { tap: 0, hold: 1, dbl: 2, toggle: 3 };
  const K = { NONE: 0, PAD: 1, KBD: 2, MSE: 3, MEDIA: 4, SHIFT: 5, MACRO: 6, SYS: 7 };

  const PAD_EXTRA = {
    'LS (L3)': BTN.LS, 'RS (R3)': BTN.RS,
    'LS UP': 0x40, 'LS DOWN': 0x41, 'LS LEFT': 0x42, 'LS RIGHT': 0x43,
    'RS UP': 0x44, 'RS DOWN': 0x45, 'RS LEFT': 0x46, 'RS RIGHT': 0x47
  };
  const KBD_NAMED = {
    SPACE: 0x2C, 'L-SHIFT': 0xE1, 'L-CTRL': 0xE0, 'L-ALT': 0xE2, 'R-SHIFT': 0xE5,
    'R-CTRL': 0xE4, 'R-ALT': 0xE6, 'L-GUI': 0xE3, 'R-GUI': 0xE7,
    CMD: 0xE3, WIN: 0xE3, OPTION: 0xE2,
    TAB: 0x2B, ESC: 0x29, ENTER: 0x28, RETURN: 0x28,
    BACKSPACE: 0x2A, BKSP: 0x2A, CAPS: 0x39, CAPSLOCK: 0x39,
    UP: 0x52, DOWN: 0x51, LEFT: 0x50, RIGHT: 0x4F,
    PRTSC: 0x46, SCRLK: 0x47, PAUSE: 0x48,
    INS: 0x49, INSERT: 0x49, HOME: 0x4A, PGUP: 0x4B, PAGEUP: 0x4B,
    DEL: 0x4C, DELETE: 0x4C, END: 0x4D, PGDN: 0x4E, PAGEDOWN: 0x4E,
    MINUS: 0x2D, '-': 0x2D, EQUAL: 0x2E, '=': 0x2E,
    LBRACKET: 0x2F, '[': 0x2F, RBRACKET: 0x30, ']': 0x30,
    BACKSLASH: 0x31, '\\': 0x31, SEMICOLON: 0x33, ';': 0x33,
    QUOTE: 0x34, "'": 0x34, GRAVE: 0x35, '`': 0x35, '~': 0x0235,
    COMMA: 0x36, ',': 0x36, PERIOD: 0x37, '.': 0x37, SLASH: 0x38, '/': 0x38,
    // Shifted US QWERTY punctuation: high byte = HID modifier mask held with the key
    // (0x02 = L-SHIFT).  Firmware from 2026-12-26 sends it; older firmware rejects it.
    '!': 0x021E, '@': 0x021F, '#': 0x0220, '$': 0x0221, '%': 0x0222,
    '^': 0x0223, '&': 0x0224, '*': 0x0225, '(': 0x0226, ')': 0x0227,
    '_': 0x022D, '+': 0x022E, '{': 0x022F, '}': 0x0230, '|': 0x0231,
    ':': 0x0233, '"': 0x0234, '<': 0x0236, '>': 0x0237, '?': 0x0238,
    // Numpad
    NUMLOCK: 0x53, KP_SLASH: 0x54, KP_ASTERISK: 0x55, KP_MINUS: 0x56,
    KP_PLUS: 0x57, KP_ENTER: 0x58,
    KP_1: 0x59, KP_2: 0x5A, KP_3: 0x5B, KP_4: 0x5C, KP_5: 0x5D,
    KP_6: 0x5E, KP_7: 0x5F, KP_8: 0x60, KP_9: 0x61, KP_0: 0x62, KP_DOT: 0x63,
    KP_EQUAL: 0x67, APP: 0x65, 'NONUS-HASH': 0x32, 'NONUS-BSLASH': 0x64,
    INTL1: 0x87, INTL2: 0x88, INTL3: 0x89, INTL4: 0x8A, INTL5: 0x8B, LANG1: 0x90, LANG2: 0x91
  };
  // Modifier names usable as "CTRL+SHIFT+T" prefixes (HID modifier bits).
  const MODS = {
    CTRL: 0x01, 'L-CTRL': 0x01, SHIFT: 0x02, 'L-SHIFT': 0x02, ALT: 0x04, 'L-ALT': 0x04, OPTION: 0x04,
    GUI: 0x08, 'L-GUI': 0x08, CMD: 0x08, WIN: 0x08,
    'R-CTRL': 0x10, 'R-SHIFT': 0x20, 'R-ALT': 0x40, 'R-GUI': 0x80
  };
  const MOD_ORDER = [[0x01, 'CTRL'], [0x02, 'SHIFT'], [0x04, 'ALT'], [0x08, 'GUI'],
                     [0x10, 'R-CTRL'], [0x20, 'R-SHIFT'], [0x40, 'R-ALT'], [0x80, 'R-GUI']];
  const MSE = {
    'LEFT CLICK': 1, 'RIGHT CLICK': 2, 'MIDDLE CLICK': 3, 'BACK (BTN4)': 4, 'FORWARD (BTN5)': 5,
    'WHEEL UP': 0x10, 'WHEEL DOWN': 0x11,
    'CURSOR UP': 0x20, 'CURSOR DOWN': 0x21, 'CURSOR LEFT': 0x22, 'CURSOR RIGHT': 0x23,
    'SNIPER DPI (0.4x)': 0x30, 'GYRO CLUTCH (PAUSE)': 0x31, 'GYRO ENABLE (HOLD)': 0x32,
    'GYRO RE-CENTER': 0x33
  };
  const MEDIA = {
    'PLAY/PAUSE': [K.MEDIA, 0xCD], 'MUTE MIC': [K.MEDIA, 0xE2], 'VOL UP': [K.MEDIA, 0xE9],
    'VOL DOWN': [K.MEDIA, 0xEA], 'NEXT TRACK': [K.MEDIA, 0xB5], 'PREV TRACK': [K.MEDIA, 0xB6],
    'STOP': [K.MEDIA, 0xB7], 'FAST FORWARD': [K.MEDIA, 0xB3], 'REWIND': [K.MEDIA, 0xB4],
    'BRIGHTNESS UP': [K.MEDIA, 0x6F], 'BRIGHTNESS DOWN': [K.MEDIA, 0x70],
    'CALCULATOR': [K.MEDIA, 0x192], 'BROWSER HOME': [K.MEDIA, 0x223],
    'BROWSER BACK': [K.MEDIA, 0x224], 'BROWSER FORWARD': [K.MEDIA, 0x225],
    'BROWSER REFRESH': [K.MEDIA, 0x227], 'BROWSER SEARCH': [K.MEDIA, 0x221],
    SCREENSHOT: [K.KBD, 0x46]
  };

  /* Key name -> 16-bit code: low byte HID keyboard usage (<= 0xE7), high byte
   * modifier mask held with it.  Accepts "A", "F13", "PGDN", "!", "0x2D" and
   * combos "CTRL+SHIFT+T" / "CMD+SPACE" / "SHIFT++". */
  function kbdUsage(name) {
    const raw = String(name).trim();
    const combo = /^((?:[A-Za-z-]+\+)+)(.+)$/.exec(raw);
    if (combo) {
      const toks = combo[1].slice(0, -1).split('+').map(t => t.toUpperCase());
      if (toks.every(t => t in MODS)) {
        const base = baseUsage(combo[2]);
        if (base === undefined) return undefined;
        return (toks.reduce((m, t) => m | MODS[t], 0) << 8) | base;
      }
    }
    return baseUsage(raw);
  }
  function baseUsage(name) {
    const raw = String(name).trim();
    const ok = v => ((v & 0xFF) <= 0xE7 ? v : undefined);
    const hexM = /^0x([0-9a-fA-F]{1,4})$/.exec(raw);
    if (hexM) return ok(parseInt(hexM[1], 16));
    const n = raw.replace(/\s*\(.*\)$/, '').trim().toUpperCase();   // "R (RELOAD)" -> "R"
    if (/^[A-Z]$/.test(n)) return 0x04 + n.charCodeAt(0) - 65;
    if (/^[1-9]$/.test(n)) return 0x1E + Number(n) - 1;
    if (n === '0') return 0x27;
    const f = /^F([1-9]|1[0-9]|2[0-4])$/.exec(n);
    if (f) {
      const fn = Number(f[1]);
      return fn <= 12 ? (0x3A + fn - 1) : (0x68 + fn - 13);
    }
    if (raw in KBD_NAMED) return KBD_NAMED[raw];
    if (n in KBD_NAMED) return KBD_NAMED[n];
    return undefined;
  }

  /* "DOMAIN: NAME" -> [kind, code], null for "no binding", or throws. */
  function parseAction(s) {
    if (s == null) return null;
    s = String(s).trim();
    if (s === '' || s === 'NONE' || s.startsWith('↳') || s.startsWith('INHERIT')) return null;
    const m = /^([A-Z]+):\s*(.+)$/.exec(s);
    if (!m) throw new Error(`unrecognised action "${s}"`);
    const dom = m[1], name = m[2].trim();
    switch (dom) {
      case 'PAD': {
        if (name.startsWith('DISABLED')) return [K.NONE, 0];
        if (name === 'ANALOG XY') return null;
        if (name in BTN) return [K.PAD, BTN[name]];
        if (name in PAD_EXTRA) return [K.PAD, PAD_EXTRA[name]];
        break;
      }
      case 'KBD': {
        const u = kbdUsage(name);
        if (u !== undefined) return [K.KBD, u];
        break;
      }
      case 'MSE':
        if (name in MSE) return [K.MSE, MSE[name]];
        break;
      case 'SHIFT': {
        const sm = /^SET\s*([1-4])\s*\((HOLD|TOGGLE)\)$/.exec(name);
        if (sm) return [K.SHIFT, Number(sm[1]) | (sm[2] === 'TOGGLE' ? 0x100 : 0)];
        break;
      }
      case 'MACRO': {
        const mm = /^M([1-8])\b/.exec(name);
        if (mm) return [K.MACRO, Number(mm[1]) - 1];
        break;
      }
      case 'MEDIA':
        if (name in MEDIA) return MEDIA[name];
        break;
      case 'SYS':
        if (name === 'PROFILE CYCLE') return [K.SYS, 1];
        if (name === 'HAIR TRIG TOGGLE') return [K.SYS, 2];
        break;
      default:
        break;
    }
    throw new Error(`unsupported action "${s}"`);
  }

  function crc16(bytes, from, to) {
    let crc = 0xFFFF;
    for (let i = from; i < to; i++) {
      crc ^= bytes[i] << 8;
      for (let b = 0; b < 8; b++) crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF;
    }
    return crc;
  }

  /* 12-byte gyro block (firmware include/g7_gyro.h, notes/19). */
  const GMODE = { OFF: 0, MOUSE: 1, RSTICK: 2, LSTICK: 3, DPAD: 4 };
  const GACT = { ALWAYS_SUPPRESS: 0, ADS_LT: 1, HOLD_ENABLE: 2, TOGGLE: 3, SHIFT_LAYER: 4 };
  const GSPACE = { WORLD: 0, LOCAL_YAW: 1, LOCAL_ROLL: 2, PLAYER: 3 };
  const u8 = v => Math.min(255, Math.max(0, Math.round(Number(v) || 0)));
  function gyroBlock(g, pi, warnings) {
    if (!g) return [0, 0, 0xFF, 0, 25, 20, 6, 75, 0, 80, 15, 0];
    let mode = GMODE[g.mode];
    if (mode === undefined) { warnings.push(`P${pi + 1} gyro mode ${g.mode}? (off)`); mode = 0; }
    const act = GACT[g.act] !== undefined ? GACT[g.act] : 0;
    const btn = g.btn in BTN ? BTN[g.btn] : 0xFF;
    const space = GSPACE[g.space] !== undefined ? GSPACE[g.space] : 0;
    const flags = (g.invX ? 1 : 0) | (g.invY ? 2 : 0);
    return [mode, act, btn, space, u8(g.p1), u8(g.p2), u8(g.p3), u8(g.p4), flags,
            u8(g.p5 || 0), u8(g.p6 || 0), 0];   /* p5 boost-full deg/s, p6 smoothing 0.1 deg/s */
  }

  /* ---- macros (blob v3) ----
   * store.macros[i] = { name, mode, length, steps: [{ lane, action, start, dur }] } is
   * macro M(i+1).  A step's action is "KBD: E", "PAD: A", "MSE: LEFT CLICK",
   * "MEDIA: VOL UP" or a mouse move "MSE: DX +18" / "MSE: DY -12" (counts, spread
   * over the step); a bare name ("E", "KEY_E", "BTN_A", "DY +18px") is read in the
   * step's lane.  start / dur / length are ms (length 0 = the end of the last step). */
  const MMODE = { ONCE: 0, HOLD_LOOP: 1, TOGGLE_LOOP: 2, COMPLETE: 3 };
  const MOVE = { X: 0x10, Y: 0x11 };
  const MACROS = 8, MACRO_STEPS = 64, MACRO_NAME = 16;
  function parseStep(st) {
    const a = String(st.action == null ? '' : st.action).trim();
    const mv = /^(?:MSE:\s*)?D([XY])\s*([+-]?\d+)\s*(?:PX)?$/i.exec(a);
    if (mv) {
      const n = Number(mv[2]);
      if (n < -32768 || n > 32767) throw new Error(`mouse move ${n} is out of range`);
      return [MOVE[mv[1].toUpperCase()], n & 0xFFFF];
    }
    let full = a;
    if (!/^[A-Z]+:/.test(a)) {
      const lane = String(st.lane || '').toUpperCase();
      if (lane === 'KBD') full = 'KBD: ' + a.replace(/^KEY_/i, '');
      else if (lane === 'PAD') full = 'PAD: ' + a.replace(/^BTN_/i, '').replace(/\s*\(.*\)$/, '');
      else if (lane === 'MSE' || lane === 'MEDIA') full = lane + ': ' + a;
      else throw new Error(`step "${a}" has no lane`);
    }
    const kc = parseAction(full);
    if (!kc || ![K.PAD, K.KBD, K.MSE, K.MEDIA].includes(kc[0])) {
      throw new Error(`"${a}" cannot be a macro step (keys, gamepad, mouse and media only)`);
    }
    return kc;
  }
  function stepLane(kind) {
    return kind === K.PAD ? 'PAD' : (kind === K.MSE || kind === MOVE.X || kind === MOVE.Y) ? 'MSE' : 'KBD';
  }
  function formatStep(kind, code) {
    if (kind === MOVE.X || kind === MOVE.Y) {
      const n = code > 0x7FFF ? code - 0x10000 : code;
      return `MSE: D${kind === MOVE.X ? 'X' : 'Y'} ${n < 0 ? '-' : '+'}${Math.abs(n)}`;
    }
    return formatAction(kind, code);
  }
  const msU16 = v => Math.min(65535, Math.max(0, Math.round(Number(v) || 0)));
  function macroUsed(m) {
    return !!m && ((m.steps && m.steps.length) || m.name || (m.length | 0) > 0);
  }
  function macroSection(macros, warnings) {
    const list = (macros || []).slice(0, MACROS);
    if ((macros || []).length > MACROS) warnings.push(`only ${MACROS} macros fit; the rest are not sent`);
    let count = 0;
    list.forEach((m, i) => { if (macroUsed(m)) count = i + 1; });
    if (!count) return null;
    const out = [count];
    for (let i = 0; i < count; i++) {
      const m = list[i] || {};
      const mode = MMODE[m.mode || 'ONCE'];
      if (mode === undefined) throw new Error(`M${i + 1}: unknown mode ${m.mode}`);
      let name = String(m.name || '').replace(/[^\x20-\x7E]/g, '?');
      if (name.length > MACRO_NAME) {
        warnings.push(`M${i + 1}: name cut to ${MACRO_NAME} characters`);
        name = name.slice(0, MACRO_NAME);
      }
      const steps = [];
      (m.steps || []).forEach((st, k) => {
        let kc;
        try {
          kc = parseStep(st);
        } catch (e) {
          warnings.push(`M${i + 1} step ${k + 1}: ${e.message} (skipped)`);
          return;
        }
        const start = msU16(st.start), dur = msU16(st.dur);
        steps.push(kc[0], 0, kc[1] & 0xFF, (kc[1] >> 8) & 0xFF,
                   start & 0xFF, start >> 8, dur & 0xFF, dur >> 8);
      });
      if (steps.length / 8 > MACRO_STEPS) throw new Error(`M${i + 1}: more than ${MACRO_STEPS} steps`);
      const len = msU16(m.length);
      out.push(mode, steps.length / 8, name.length, len & 0xFF, len >> 8);
      for (const ch of name) out.push(ch.charCodeAt(0));
      out.push(...steps);
    }
    return out;
  }

  /* Returns { bytes: Uint8Array, crc, warnings: [] }. */
  function encode(store) {
    const warnings = [];
    const out = [];
    const profiles = store.profiles || [];
    if (profiles.length < 1 || profiles.length > 4) throw new Error('need 1..4 profiles');
    const def = Math.min(Math.max(store.activeProfile | 0, 0), profiles.length - 1);
    const mac = macroSection(store.macros, warnings);
    out.push(0x47, 0x43, mac ? 3 : 2, profiles.length, 0, 0, 0, 0, def, 0, 0, 0);   /* v2: + gyro block, v3: + macros */
    profiles.forEach((prof, pi) => {
      const shifts = prof.shifts || [];
      for (let k = 0; k < 4; k++) {
        const t = shifts[k] && shifts[k].trigger;
        out.push(t in BTN ? BTN[t] : 0xFF);
      }
      for (let k = 0; k < 4; k++) out.push(shifts[k] && shifts[k].mode === 'TOGGLE' ? 1 : 0);
      const cntAt = out.length;
      out.push(0, 0);
      let n = 0;
      (prof.layers || []).slice(0, 5).forEach((layer, li) => {
        INPUTS.forEach(id => {
          const cell = layer[id];
          if (!cell) return;
          const flags = (cell.turbo ? 0x10 : 0) | (cell.latch ? 0x20 : 0);
          Object.keys(ACT).forEach(a => {
            let kc;
            try {
              kc = parseAction(cell[a]);
            } catch (e) {
              warnings.push(`P${pi + 1} L${li} ${id}.${a}: ${e.message} (skipped)`);
              return;
            }
            if (!kc) return;
            out.push(li, BTN[id], ACT[a] | flags, kc[0], kc[1] & 0xFF, (kc[1] >> 8) & 0xFF);
            n++;
          });
        });
        if (layer.STICK_DIR && parseActionSafe(layer.STICK_DIR.tap) && li === 0 &&
            layer.STICK_DIR.tap !== 'PAD: ANALOG XY') {
          warnings.push(`P${pi + 1} STICK_DIR remap is not supported yet (sticks pass through)`);
        }
      });
      out[cntAt] = n & 0xFF;
      out[cntAt + 1] = n >> 8;
      out.push(...gyroBlock(prof.gyro, pi, warnings));
    });
    if (mac) out.push(...mac);
    const bytes = Uint8Array.from(out);
    if (bytes.length > 3328) throw new Error(`config is ${bytes.length} B, device area is 3328 B`);
    bytes[4] = bytes.length & 0xFF;
    bytes[5] = bytes.length >> 8;
    const crc = crc16(bytes, 8, bytes.length);
    bytes[6] = crc & 0xFF;
    bytes[7] = crc >> 8;
    return { bytes, crc, warnings };
  }

  function parseActionSafe(s) {
    try { return parseAction(s); } catch (e) { return null; }
  }

  /* CDC command lines for a blob ("cfg w <off> <hex>", 48 bytes each). */
  // 24 data bytes per `cfg w` line: "cfg w 2544 " + 48 hex + CRLF = 61 bytes, so every
  // console line fits in ONE 64-byte USB packet.  Two-packet lines (48-byte chunks,
  // ~110 B) jammed the controller's CDC receive side twice (notes/18 "Console jam").
  const CHUNK = 24;
  function toLines(bytes) {
    const lines = [`cfg begin ${bytes.length}`];
    for (let off = 0; off < bytes.length; off += CHUNK) {
      let hex = '';
      for (let i = off; i < Math.min(off + CHUNK, bytes.length); i++) hex += bytes[i].toString(16).padStart(2, '0');
      lines.push(`cfg w ${off} ${hex}`);
    }
    lines.push('cfg end');
    return lines;
  }

  /* ---- decode: blob read back from the controller -> config pieces --------
   * The inverse of encode() for everything the blob carries (default profile,
   * shift triggers/modes, layer bindings, gyro block).  Names come out in a
   * form parseAction() accepts, so encode(merge(decode(b))) == b; callers
   * check that round trip before trusting the result. */
  const inv = o => { const r = {}; Object.keys(o).forEach(k => { if (!(o[k] in r)) r[o[k]] = k; }); return r; };
  const BTN_N = inv(BTN), ACT_N = inv(ACT), MSE_N = inv(MSE), GMODE_N = inv(GMODE), GACT_N = inv(GACT),
        GSPACE_N = inv(GSPACE);
  const PADX_N = {}; Object.keys(PAD_EXTRA).forEach(k => { if (!(PAD_EXTRA[k] in BTN_N) && !(PAD_EXTRA[k] in PADX_N)) PADX_N[PAD_EXTRA[k]] = k; });
  const KBD_N = {}; Object.keys(KBD_NAMED).forEach(k => { const v = KBD_NAMED[k]; if (v <= 0xFF && /^[A-Z]/.test(k) && !(v in KBD_N)) KBD_N[v] = k; });
  const SHIFTED_N = {}; Object.keys(KBD_NAMED).forEach(k => { const v = KBD_NAMED[k]; if (v > 0xFF && !(v in SHIFTED_N)) SHIFTED_N[v] = k; });
  function modPrefix(m) { return MOD_ORDER.filter(([b]) => m & b).map(([, n]) => n + '+').join(''); }
  const MEDIA_N = {}; Object.keys(MEDIA).forEach(k => { const [kind, c] = MEDIA[k]; if (kind === K.MEDIA && !(c in MEDIA_N)) MEDIA_N[c] = k; });

  function kbdName(u) {
    if (u >= 0x04 && u <= 0x1D) return String.fromCharCode(65 + u - 0x04);
    if (u >= 0x1E && u <= 0x26) return String(u - 0x1D);
    if (u === 0x27) return '0';
    if (u >= 0x3A && u <= 0x45) return 'F' + (u - 0x39);
    if (u >= 0x68 && u <= 0x73) return 'F' + (u - 0x68 + 13);
    if (u in KBD_N) return KBD_N[u];
    return '0x' + u.toString(16).toUpperCase().padStart(2, '0');
  }
  function formatAction(kind, code) {
    switch (kind) {
      case K.NONE: return 'PAD: DISABLED';
      case K.PAD: if (code in BTN_N) return 'PAD: ' + BTN_N[code];
        if (code in PADX_N) return 'PAD: ' + PADX_N[code]; break;
      case K.KBD: if (code <= 0xFF) return 'KBD: ' + kbdName(code);
        if (code in SHIFTED_N) return 'KBD: ' + SHIFTED_N[code];
        if ((code & 0xFF) <= 0xE7) return 'KBD: ' + modPrefix(code >> 8) + kbdName(code & 0xFF); break;
      case K.MSE: if (code in MSE_N) return 'MSE: ' + MSE_N[code]; break;
      case K.MEDIA: if (code in MEDIA_N) return 'MEDIA: ' + MEDIA_N[code]; break;
      case K.SHIFT: if ((code & 0xFF) >= 1 && (code & 0xFF) <= 4)
        return `SHIFT: SET ${code & 0xFF} (${code & 0x100 ? 'TOGGLE' : 'HOLD'})`; break;
      case K.MACRO: if (code < 8) return `MACRO: M${code + 1}`; break;
      case K.SYS: if (code === 1) return 'SYS: PROFILE CYCLE';
        if (code === 2) return 'SYS: HAIR TRIG TOGGLE'; break;
      default: break;
    }
    throw new Error(`cannot name binding kind ${kind} code 0x${code.toString(16)}`);
  }

  /* bytes -> { version, defProfile, profiles: [{ shifts, cells, gyro }] }.
   * cells[layer][inputId] = { tap, hold, dbl, toggle, turbo, latch } for every
   * binding present; absent ones are left out (encode() skips them too). */
  function decode(bytes) {
    const b = bytes instanceof Uint8Array ? bytes : Uint8Array.from(bytes);
    if (b.length < 12 || b[0] !== 0x47 || b[1] !== 0x43) throw new Error('not a G7 config blob');
    const ver = b[2], np = b[3], len = b[4] | (b[5] << 8), crc = b[6] | (b[7] << 8);
    if (len !== b.length) throw new Error(`length ${b.length}, header says ${len}`);
    if (crc16(b, 8, len) !== crc) throw new Error('CRC mismatch');
    if (ver < 1 || ver > 3 || np < 1 || np > 4) throw new Error(`unsupported blob v${ver}, ${np} profiles`);
    let o = 12;
    const need = n => { if (o + n > len) throw new Error('blob truncated'); };
    const profiles = [];
    for (let pi = 0; pi < np; pi++) {
      need(10);
      const shifts = [];
      for (let k = 0; k < 4; k++) shifts.push({ id: k + 1, trigger: b[o + k] in BTN_N ? BTN_N[b[o + k]] : 'NONE',
                                                mode: b[o + 4 + k] ? 'TOGGLE' : 'HOLD' });
      o += 8;
      const n = b[o] | (b[o + 1] << 8); o += 2;
      need(n * 6);
      const cells = [];
      for (let i = 0; i < n; i++, o += 6) {
        const li = b[o], id = BTN_N[b[o + 1]], fl = b[o + 2], act = ACT_N[fl & 0x0F];
        if (li > 4 || !id || !act) throw new Error(`bad binding entry ${i} in profile ${pi + 1}`);
        const cell = ((cells[li] = cells[li] || {})[id] = cells[li][id] || {});
        cell[act] = formatAction(b[o + 3], b[o + 4] | (b[o + 5] << 8));
        if (fl & 0x10) cell.turbo = true;
        if (fl & 0x20) cell.latch = true;
      }
      let gyro = null;
      if (ver >= 2) {
        need(12);
        const g = b.subarray(o, o + 12); o += 12;
        gyro = { mode: GMODE_N[g[0]] || 'OFF', act: GACT_N[g[1]] || 'ALWAYS_SUPPRESS',
                 btn: g[2] in BTN_N ? BTN_N[g[2]] : 'NONE', space: GSPACE_N[g[3]] || 'WORLD',
                 p1: g[4], p2: g[5], p3: g[6], p4: g[7], invX: !!(g[8] & 1), invY: !!(g[8] & 2),
                 p5: g[9], p6: g[10] };
      }
      profiles.push({ shifts, cells, gyro });
    }
    const macros = [];
    for (let i = 0; i < MACROS; i++) macros.push({ name: '', mode: 'ONCE', length: 0, steps: [] });
    if (ver >= 3) {
      need(1);
      const cnt = b[o++];
      if (cnt > MACROS) throw new Error(`${cnt} macros`);
      const MMODE_N = inv(MMODE);
      for (let i = 0; i < cnt; i++) {
        need(5);
        const mode = MMODE_N[b[o]], n = b[o + 1], nl = b[o + 2], length = b[o + 3] | (b[o + 4] << 8);
        if (!mode || n > MACRO_STEPS || nl > MACRO_NAME) throw new Error(`bad macro M${i + 1}`);
        o += 5;
        need(nl + n * 8);
        const name = String.fromCharCode(...b.subarray(o, o + nl)); o += nl;
        const steps = [];
        for (let k = 0; k < n; k++, o += 8) {
          const kind = b[o], code = b[o + 2] | (b[o + 3] << 8);
          steps.push({ lane: stepLane(kind), action: formatStep(kind, code),
                       start: b[o + 4] | (b[o + 5] << 8), dur: b[o + 6] | (b[o + 7] << 8) });
        }
        macros[i] = { name, mode, length, steps };
      }
    }
    if (o !== len) throw new Error(`${len - o} bytes left over`);
    return { version: ver, defProfile: b[8], profiles, macros };
  }

  /* Put a decode() result into a workbench configStore.  Every input the blob
   * can carry is reset first (base: 'NONE', swap sets: inherit) so bindings
   * that are not on the controller do not survive from the UI's defaults. */
  function mergeInto(store, dec) {
    store.activeProfile = Math.min(dec.defProfile, dec.profiles.length - 1);
    dec.profiles.forEach((dp, pi) => {
      const prof = store.profiles[pi];
      if (!prof) return;
      prof.shifts = dp.shifts.map(x => ({ ...x }));
      prof.layers = prof.layers || [];
      for (let li = 0; li < 5; li++) {
        const layer = (prof.layers[li] = prof.layers[li] || {});
        INPUTS.forEach(id => {
          const c = (layer[id] = layer[id] || {});
          c.tap = li === 0 ? 'NONE' : `↳ INHERIT (${id})`;
          c.hold = c.dbl = c.toggle = 'NONE';
          c.turbo = c.latch = false;
          const d = dp.cells[li] && dp.cells[li][id];
          if (d) Object.assign(c, d);
        });
      }
      if (dp.gyro) prof.gyro = Object.assign(prof.gyro || {}, dp.gyro);
    });
    store.macros = dec.macros.map(m => ({ ...m, steps: m.steps.map(st => ({ ...st })) }));
    return store;
  }

  // The name tables are exported read-only for tools/g7-config (the config skill),
  // so its vocabulary is exactly what this encoder accepts.
  const api = { encode, decode, mergeInto, parseAction, formatAction, crc16, toLines, BTN,
                kbdUsage, kbdName, KBD_NAMED, MODS, MSE, MEDIA, ACT, K, PAD_EXTRA, INPUTS,
                GMODE, GACT, GSPACE, parseStep, formatStep, stepLane, MMODE, MOVE,
                MACROS, MACRO_STEPS, MACRO_NAME };
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  root.G7Cfg = api;
})(typeof window !== 'undefined' ? window : globalThis);
