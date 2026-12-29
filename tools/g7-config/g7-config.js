#!/usr/bin/env node
/* g7-config: read, change and verify the G7 Pro's button / layer / gyro settings
 * over its USB console.  Used by the g7-config skill (.claude/skills/g7-config).
 *
 * Where the truth comes from:
 *   - names and the config format: the workbench encoder tools/g7-workbench/g7cfg.js
 *     (the same code the workbench writes with);
 *   - what the controller will do: impl/g7pro-fw/build/cfgsim, the firmware's own
 *     blob parser and button engine (src/core/g7_remap.c) built for this computer;
 *   - what the controller holds: read back over USB before and after every write.
 * Only `cfg ...` console commands are ever sent to the controller.
 * Macros (M1-M8, blob v3) are global: every profile can bind them.
 *
 *   g7-config vocab                      every valid name, layer, slot and gyro field
 *   g7-config show [--profile N] [--json] [--from FILE] [--save FILE]
 *   g7-config plan EDITS.json|-  [--from FILE]   check + simulate + plain diff; saves the plan
 *   g7-config apply                      write the saved plan, read it back, keep a backup
 *   g7-config undo                       plan a return to the config before the last apply
 *   g7-config history                    list the backups
 *   g7-config try --input ID [--ms N] [--watch N] [--profile N]
 *                                        press an input on the real controller (cfg press), record
 *                                        what its engine outputs (nothing reaches the host), and
 *                                        compare that with the simulation of the same press
 * Options: --port PATH (default: the controller's /dev/cu.usbmodemG7PRO*). */
'use strict';
const fs = require('fs');
const path = require('path');
const os = require('os');
const tty = require('tty');
const { spawnSync } = require('child_process');

const ROOT = path.resolve(__dirname, '..', '..');
const FW = path.join(ROOT, 'impl', 'g7pro-fw');
const G7Cfg = require(path.join(ROOT, 'tools', 'g7-workbench', 'g7cfg.js'));
const { BTN, K, INPUTS, GMODE, GACT, GSPACE } = G7Cfg;
const STATE = process.env.G7_CONFIG_STATE || (process.platform === 'win32'
  ? path.join(process.env.LOCALAPPDATA || os.homedir(), 'g7-config')
  : path.join(process.env.XDG_STATE_HOME || path.join(os.homedir(), '.local', 'state'), 'g7-config'));
const HISTORY = path.join(STATE, 'history');
const PLAN_FILE = path.join(STATE, 'plan.json');

const LAYERS = ['Base', 'Shift 1', 'Shift 2', 'Shift 3', 'Shift 4'];
const SLOTS = ['tap', 'hold', 'dbl', 'toggle'];          /* = G7_ACT_* order */
const SLOT_WORD = { tap: 'tap', hold: 'hold', dbl: 'double tap', toggle: 'toggle' };
/* Key combos that close or quit what has focus (checked live 2026-12-28: CTRL+ALT+F4 closed WoW). */
function riskyCombo(action) {
  const m = /^KBD: (.+)$/.exec(action || '');
  if (!m) return '';
  const parts = m[1].split('+'), key = parts.pop();
  const has = re => parts.some(p => re.test(p));
  const ctrl = has(/CTRL$/), alt = has(/(ALT|OPTION)$/), gui = has(/(GUI|CMD|WIN)$/);
  if (key === 'F4' && alt) return 'Alt+F4 closes the window that has focus (on Windows, also with Ctrl or Shift added)';
  if (key === 'F4' && ctrl) return 'Ctrl+F4 closes the tab or document that has focus';
  if ((key === 'W' || key === 'Q') && gui) return `Cmd+${key} closes or quits the app that has focus on a Mac`;
  if (key === 'W' && ctrl) return 'Ctrl+W closes the tab or window that has focus';
  if (key === 'TAB' && alt) return 'Alt+Tab switches away from the game';
  if ((key === 'DEL' || key === 'DELETE') && ctrl && alt) return 'Ctrl+Alt+Delete opens the Windows security screen';
  return '';
}
const LABEL = {
  A: 'A button', B: 'B button', X: 'X button', Y: 'Y button', LB: 'Left bumper', RB: 'Right bumper',
  LT: 'Left trigger', RT: 'Right trigger', L4: 'L4 back paddle', R4: 'R4 back paddle',
  L5: 'L5 top button', R5: 'R5 top button', LS: 'Left stick click', RS: 'Right stick click',
  DUP: 'D-pad up', DDN: 'D-pad down', DLT: 'D-pad left', DRT: 'D-pad right', VIEW: 'View',
  MENU: 'Menu', SHARE: 'Share', HOME: 'Home', M: 'M button'
};
const label = id => `${id} (${LABEL[id] || id})`;
const BTN_NAME = {}; Object.keys(BTN).forEach(k => { BTN_NAME[BTN[k]] = k; });
/* Workbench slider ranges (tools/g7-workbench/index.html sl-gp1..6): outside them is
 * allowed by the firmware (0..255) but untested, so it is a warning. */
const GYRO_RANGE = { p1: [5, 80], p2: [0, 100], p3: [0, 50], p4: [25, 150], p5: [20, 250], p6: [0, 60] };
const GYRO_DEFAULT = { mode: 'OFF', act: 'ALWAYS_SUPPRESS', btn: 'NONE', space: 'WORLD',
                       p1: 25, p2: 20, p3: 6, p4: 75, p5: 80, p6: 15, invX: false, invY: false };

class UserError extends Error {}

/* ---------- firmware facts read from the headers (no copies) ---------- */
function fwHeader(file) { return fs.readFileSync(path.join(FW, 'include', file), 'utf8'); }
function fwConst(name, file = 'g7_remap.h') {
  const m = new RegExp(`#define\\s+${name}\\s+(\\d+)`).exec(fwHeader(file));
  if (!m) throw new Error(`${name} not found in include/${file}`);
  return Number(m[1]);
}
const HOLD_MS = fwConst('G7_REMAP_HOLD_MS');
const DBL_MS = fwConst('G7_REMAP_DBL_MS');
const PULSE_MS = fwConst('G7_REMAP_PULSE_MS');
const TURBO_MS = fwConst('G7_REMAP_TURBO_MS');
/* G7_EE_CFG_SIZE = (A_END - A_BASE) + (B_END - B_BASE), from g7_eemap.h */
const CFG_SIZE = (() => {
  const t = fwHeader('g7_eemap.h');
  const v = n => Number((new RegExp(`#define\\s+${n}\\s+(0x[0-9A-Fa-f]+)`).exec(t) || [])[1]);
  const size = v('G7_EE_CFG_A_END') - v('G7_EE_CFG_A_BASE') + v('G7_EE_CFG_B_END') - v('G7_EE_CFG_B_BASE');
  if (!(size > 0)) throw new Error('could not read the config area size from include/g7_eemap.h');
  return size;
})();
/* Comments of an enum in a firmware header, in value order: [[NAME, text], ...]. */
function enumDocs(file, prefix) {
  const out = [], re = new RegExp(`(${prefix}\\w+)[^/\\n,]*,?\\s*/\\*([\\s\\S]*?)\\*/`, 'g');
  let m;
  while ((m = re.exec(fwHeader(file)))) out.push([m[1], m[2].replace(/\s+/g, ' ').trim()]);
  return out;
}

/* ---------- small helpers ---------- */
const hex = b => Buffer.from(b).toString('hex');
const unhex = h => Uint8Array.from(Buffer.from(h, 'hex'));
const crcOf = b => (b[6] | (b[7] << 8)).toString(16).padStart(4, '0');
const sameBytes = (a, b) => a.length === b.length && a.every((v, i) => v === b[i]);
const clone = o => JSON.parse(JSON.stringify(o));

function canon(action) {          /* -> canonical name, 'NONE', or throws */
  const kc = G7Cfg.parseAction(action);
  return kc ? G7Cfg.formatAction(kc[0], kc[1]) : 'NONE';
}
function say(action) {
  if (action == null || action === 'NONE') return 'nothing';
  const m = /^([A-Z]+):\s*(.+)$/.exec(action);
  if (!m) return action;
  if (m[1] === 'PAD' && m[2].startsWith('DISABLED')) return 'disabled (does nothing)';
  if (m[1] === 'SHIFT') {
    const s = /SET\s*([1-4])\s*\((HOLD|TOGGLE)\)/.exec(m[2]);
    if (s) return s[2] === 'HOLD' ? `Shift ${s[1]} while held` : `Shift ${s[1]} on/off`;
  }
  const word = { PAD: 'gamepad', KBD: 'keyboard', MSE: 'mouse', MEDIA: 'media key', SYS: 'system', MACRO: 'macro' };
  return `${word[m[1]] || m[1]} ${m[2]}`;
}

/* ---------- the config model (the workbench's configStore shape) ---------- */
function blankProfile() {
  const layers = [];
  for (let li = 0; li < 5; li++) {
    const L = {};
    INPUTS.forEach(id => { L[id] = { tap: 'NONE', hold: 'NONE', dbl: 'NONE', toggle: 'NONE', turbo: false, latch: false }; });
    layers.push(L);
  }
  return { shifts: [1, 2, 3, 4].map(id => ({ id, trigger: 'NONE', mode: 'HOLD' })), layers, gyro: null };
}
const blankMacro = () => ({ name: '', mode: 'ONCE', length: 0, steps: [] });
const MMODES = Object.keys(G7Cfg.MMODE);
const MMODE_WORD = { ONCE: 'plays once, stops when released', HOLD_LOOP: 'repeats while held',
                     TOGGLE_LOOP: 'press to start repeating, press again to stop', COMPLETE: 'plays once, always to the end' };
/* What the firmware runs with no stored config (g7_rprofile_identity). */
function identityStore() {
  const st = { activeProfile: 0, profiles: [blankProfile()], macros: Array.from({ length: 8 }, blankMacro) };
  INPUTS.forEach(id => { st.profiles[0].layers[0][id].tap = canon('PAD: ' + id); });
  st.profiles[0].gyro = clone(GYRO_DEFAULT);
  return st;
}
function normStep(x) {
  const kc = G7Cfg.parseStep(x);
  return { lane: G7Cfg.stepLane(kc[0]), action: G7Cfg.formatStep(kc[0], kc[1]), start: x.start | 0, dur: x.dur | 0 };
}
function normalize(st) {
  st.profiles.forEach(p => p.layers.forEach(L => INPUTS.forEach(id => {
    const c = L[id];
    SLOTS.forEach(a => { c[a] = canon(c[a]); });
    c.turbo = !!c.turbo; c.latch = !!c.latch;
  })));
  const ms = st.macros || [];
  st.macros = Array.from({ length: 8 }, (_, i) => {
    const m = ms[i] || blankMacro();
    return { name: String(m.name || ''), mode: m.mode || 'ONCE', length: m.length | 0, steps: (m.steps || []).map(normStep) };
  });
  return st;
}
function storeFromBlob(bytes) {
  const dec = G7Cfg.decode(bytes);
  const st = { activeProfile: 0, profiles: dec.profiles.map(() => blankProfile()), macros: [] };
  G7Cfg.mergeInto(st, dec);
  normalize(st);
  st.profiles.forEach(p => { p.shifts = p.shifts.map((s, k) => ({ id: k + 1, trigger: s.trigger, mode: s.mode })); });
  if (!sameBytes(G7Cfg.encode(st).bytes, bytes)) {
    throw new UserError('This tool cannot represent the controller\'s config exactly (it does not re-encode ' +
                        'to the same bytes), so it will not edit it.  Use the workbench.');
  }
  return st;
}
const cellUsed = c => SLOTS.some(a => c[a] !== 'NONE');
const macroOf = action => { const m = /^MACRO: M([1-8])$/.exec(action); return m ? Number(m[1]) - 1 : -1; };
const macroEnd = m => Math.max(0, ...m.steps.map(x => x.start + Math.max(1, x.dur)));
const macroCycle = m => Math.max(m.length | 0, macroEnd(m));
function stepWords(x) {
  const mv = /^MSE: D([XY]) ([+-])(\d+)$/.exec(x.action);
  const what = mv ? `mouse moves ${mv[1] === 'X' ? (mv[2] === '+' ? 'right' : 'left') : (mv[2] === '+' ? 'down' : 'up')} ${mv[3]}`
                  : say(x.action);
  return `${what} at ${x.start} ms for ${x.dur} ms`;
}
function describeMacro(m, i) {
  if (!m.steps.length) return `M${i + 1}${m.name ? ` "${m.name}"` : ''}: empty`;
  const len = m.length ? `, repeats every ${macroCycle(m)} ms` : '';
  return `M${i + 1}${m.name ? ` "${m.name}"` : ''}: ${MMODE_WORD[m.mode]} (${m.mode})${len}, ${m.steps.length} step${m.steps.length > 1 ? 's' : ''}: ` +
         m.steps.map(stepWords).join('; ');
}
/* Where macro i is bound: ["Profile 1 · Base · R5 · hold", ...] */
function macroUses(st, i) {
  const uses = [];
  st.profiles.forEach((p, pi) => p.layers.forEach((L, li) => INPUTS.forEach(id => SLOTS.forEach(a => {
    if (macroOf(L[id][a]) === i) uses.push({ pi, li, id, slot: a, text: `Profile ${pi + 1} · ${LAYERS[li]} · ${id} · ${SLOT_WORD[a]}` });
  }))));
  return uses;
}

/* ---------- the firmware simulator (cfgsim) ---------- */
let simBin = null;
function sim(lines) {
  if (!simBin) {
    const r = spawnSync('make', ['-s', '-C', FW, 'cfgsim'], { encoding: 'utf8' });
    if (r.status !== 0) throw new Error('could not build the firmware simulator (make cfgsim):\n' + r.stdout + r.stderr);
    simBin = path.join(FW, 'build', 'cfgsim');
  }
  const r = spawnSync(simBin, [], { input: lines.join('\n') + '\n', encoding: 'utf8',
                                    env: Object.assign({}, process.env, { ASAN_OPTIONS: 'detect_leaks=0' }) });
  if (r.status !== 0) throw new Error('firmware simulator failed:\n' + r.stderr);
  return r.stdout.split('\n').filter(Boolean);
}
const FW_ERR = { '-1': 'bad header, magic or version', '-2': 'wrong length', '-3': 'CRC mismatch',
                 '-4': 'bad profile section (shift button or mode)', '-5': 'bad binding entry (layer, input, slot or action)',
                 '-7': 'bad macro section (mode, step count, name or step action)' };

function gyroBytes(g) {
  g = g || GYRO_DEFAULT;
  return [GMODE[g.mode], GACT[g.act], g.btn in BTN ? BTN[g.btn] : 255, GSPACE[g.space],
          g.p1, g.p2, g.p3, g.p4, (g.invX ? 1 : 0) | (g.invY ? 2 : 0), g.p5 || 0, g.p6 || 0];
}
/* The compiled view this tool expects, in cfgsim's `dump` format. */
function expectedDump(st) {
  const out = [];
  st.profiles.forEach((p, pi) => {
    p.shifts.forEach((s, k) => out.push(`P ${pi} shift ${k} ${s.trigger in BTN ? BTN[s.trigger] : 255} ${s.mode === 'TOGGLE' ? 1 : 0}`));
    p.layers.forEach((L, li) => INPUTS.forEach(id => {
      const c = L[id];
      let set = 0;
      const b = SLOTS.map((a, ai) => { const kc = G7Cfg.parseAction(c[a]); if (!kc) return '0 0'; set |= 1 << ai; return `${kc[0]} ${kc[1]}`; });
      if (set) out.push(`P ${pi} cell ${li} ${BTN[id]} ${set} ${(c.turbo ? 1 : 0) | (c.latch ? 2 : 0)} ${b.join(' ')}`);
    }));
    out.push(`P ${pi} gyro ${gyroBytes(p.gyro).join(' ')}`);
  });
  (st.macros || []).forEach((m, i) => {
    if (!m.steps.length) return;
    out.push(`M ${i} ${G7Cfg.MMODE[m.mode]} ${m.steps.length} ${macroCycle(m)}`);
    m.steps.forEach((x, k) => {
      const kc = G7Cfg.parseStep(x);
      out.push(`S ${i} ${k} ${kc[0]} ${kc[1]} ${x.start} ${x.dur}`);
    });
  });
  return out;
}
/* The firmware's verdict on a blob: its own validator, and whether its compiled
 * view equals what this tool means. */
function firmwareCheck(st, bytes) {
  const out = sim([`blob ${hex(bytes)}`, 'dump']);
  const rc = Number(/^valid (-?\d+)/.exec(out[0])[1]);
  if (rc < 1) return { ok: false, text: `REJECTED by the firmware's parser (rc=${rc}: ${FW_ERR[rc] || '?'})` };
  const got = out.slice(1, out.indexOf('end'));
  const want = expectedDump(st);
  for (let i = 0; i < Math.max(got.length, want.length); i++) {
    if (got[i] !== want[i]) {
      return { ok: false, text: `MISMATCH: the firmware reads "${got[i] || '(nothing)'}" where this tool means "${want[i] || '(nothing)'}"` };
    }
  }
  const nm = (st.macros || []).filter(m => m.steps.length).length;
  return { ok: true, text: `OK: the firmware's own parser accepts it (${rc} profile${rc > 1 ? 's' : ''}` +
                           `${nm ? `, ${nm} macro${nm > 1 ? 's' : ''}` : ''}) and reads every binding${nm ? ' and macro step' : ''} exactly as intended` };
}

/* ---------- behaviour simulation on the firmware's button engine ---------- */
function expectTokens(kc) {
  const [k, c] = kc;
  if (k === K.NONE) return [];
  if (k === K.PAD) {
    if (c < INPUTS.length) return [`pad:${c}`];
    return [{ 0x40: 'ly:+', 0x41: 'ly:-', 0x42: 'lx:-', 0x43: 'lx:+', 0x44: 'ry:+', 0x45: 'ry:-', 0x46: 'rx:-', 0x47: 'rx:+' }[c]];
  }
  if (k === K.KBD) {
    const t = [], low = c & 0xFF;
    let mods = c >> 8;
    if (low >= 0xE0 && low <= 0xE7) mods |= 1 << (low - 0xE0); else if (low) t.push(`key:${low}`);
    for (let b = 0; b < 8; b++) if (mods & (1 << b)) t.push(`modbit:${b}`);
    return t;
  }
  if (k === K.MSE) {
    if (c >= 1 && c <= 5) return [`mbtn:${c}`];
    return [{ 0x10: 'wheel:up', 0x11: 'wheel:down', 0x20: 'my:-', 0x21: 'my:+', 0x22: 'mx:-', 0x23: 'mx:+',
              0x30: 'greq:1', 0x31: 'greq:2', 0x32: 'greq:4', 0x33: 'greq:8' }[c]];
  }
  if (k === K.MEDIA) return [`media:${c}`];
  if (k === K.SHIFT) return [`layer:${c & 0xFF}`];
  if (k === K.SYS) return [`event:${c}`];
  return ['unsup'];
}
const MOD_NAME = ['L-CTRL', 'L-SHIFT', 'L-ALT', 'L-GUI', 'R-CTRL', 'R-SHIFT', 'R-ALT', 'R-GUI'];
function tokenWords(t) {
  const [k, v] = t.split(':');
  const dir = { 'lx:-': 'left', 'lx:+': 'right', 'ly:+': 'up', 'ly:-': 'down' };
  switch (k) {
    case 'pad': return 'gamepad ' + BTN_NAME[v];
    case 'key': return 'keyboard ' + G7Cfg.kbdName(Number(v));
    case 'modbit': return 'keyboard ' + MOD_NAME[v];
    case 'mbtn': return 'mouse ' + ['LEFT CLICK', 'RIGHT CLICK', 'MIDDLE CLICK', 'BACK', 'FORWARD'][v - 1];
    case 'wheel': return 'mouse wheel ' + v;
    case 'mx': return 'mouse cursor ' + (v === '+' ? 'right' : 'left');
    case 'my': return 'mouse cursor ' + (v === '+' ? 'down' : 'up');
    case 'media': try { return say(G7Cfg.formatAction(K.MEDIA, Number(v))); } catch (e) { return `media usage ${v}`; }
    case 'lx': case 'ly': return 'left stick ' + dir[`l${k[1]}:${v}`];
    case 'rx': case 'ry': return 'right stick ' + dir[`l${k[1]}:${v}`];
    case 'lt': return 'left trigger pulled';
    case 'rt': return 'right trigger pulled';
    case 'layer': return `Shift ${v} turned on`;
    case 'event': return v === '1' ? 'profile cycle' : 'hair-trigger toggle';
    case 'greq': return { 1: 'gyro sniper', 2: 'gyro clutch (pause)', 4: 'gyro on', 8: 'gyro re-center' }[v];
    case 'unsup': return 'an empty macro (nothing)';
    default: return t;
  }
}
const simple = c => c.hold === 'NONE' && c.dbl === 'NONE';
/* How to get into layer li in the firmware: steps for cfgsim + words, or null. */
function reach(p, li) {
  if (li === 0) return { steps: [], words: '' };
  const s = p.shifts[li - 1];
  if (s.trigger !== 'NONE') {
    const i = BTN[s.trigger];
    return s.mode === 'TOGGLE'
      ? { steps: [`press ${i}`, 'run 30', `release ${i}`, 'run 30'], words: `press ${s.trigger} once (Shift ${li} on), then ` }
      : { steps: [`press ${i}`, 'run 30'], words: `hold ${s.trigger}, then ` };
  }
  for (const id of INPUTS) {
    const c = p.layers[0][id];
    if (c.tap === `SHIFT: SET ${li} (HOLD)` && simple(c)) return { steps: [`press ${BTN[id]}`, 'run 30'], words: `hold ${id}, then ` };
    if (c.tap === `SHIFT: SET ${li} (TOGGLE)` && simple(c)) {
      return { steps: [`press ${BTN[id]}`, 'run 30', `release ${BTN[id]}`, 'run 30'], words: `press ${id} once (Shift ${li} on), then ` };
    }
  }
  return null;
}
function slotSteps(i, slot) {
  switch (slot) {
    case 'tap': return { steps: [`press ${i}`, 'run 30', `release ${i}`, 'run 250'], words: 'tap' };
    case 'hold': return { steps: [`press ${i}`, `run ${HOLD_MS + 150}`, `release ${i}`, 'run 60'], words: 'hold', after: ` for ${HOLD_MS + 150} ms` };
    case 'dbl': return { steps: [`press ${i}`, 'run 30', `release ${i}`, 'run 40', `press ${i}`, 'run 60', `release ${i}`, 'run 250'], words: 'double-tap' };
    default: return { steps: [`press ${i}`, 'run 30', `release ${i}`, 'run 100'], words: 'press', after: ' once (toggle on)' };
  }
}
/* Simulate every bound slot of one cell; returns [{ ok, text }]. */
function simulateCell(st, bytes, pi, li, id) {
  const p = st.profiles[pi], c = p.layers[li][id], res = [];
  const r = reach(p, li);
  if (!r) return [{ ok: true, text: `SKIP profile ${pi + 1}: ${id} in ${LAYERS[li]} not simulated, nothing turns ${LAYERS[li]} on (see warnings)` }];
  const i = BTN[id];
  if (p.shifts.some(s => s.trigger === id && s.id === li)) {   /* a shift button's own binding: held with it */
    if (c.tap === 'NONE') return res;
    const last = steps => sim([`blob ${hex(bytes)}`, `profile ${pi}`, 'run 20', ...steps, 'report'])
      .filter(l => l.startsWith('out')).pop().split(' ').slice(1);
    const base = new Set(last(['run 300'])), got = last([`press ${i}`, 'run 300']);
    const seen = got.filter(t => !base.has(t)), want = [...expectTokens(G7Cfg.parseAction(c.tap)), `layer:${li}`];
    const ok = want.every(t => seen.includes(t));
    res.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} profile ${pi + 1}: hold ${id} (300 ms) -> ${seen.map(tokenWords).join(' + ') || 'nothing'}` +
                         (ok ? '' : `  (expected ${want.map(tokenWords).join(' + ')})`) });
    return res;
  }
  for (const slot of SLOTS) {
    if (c[slot] === 'NONE') continue;
    const kc = G7Cfg.parseAction(c[slot]);
    const s = slotSteps(i, slot);
    const run = steps => sim([`blob ${hex(bytes)}`, `profile ${pi}`, ...r.steps, 'run 20', 'report', ...steps, 'report']);
    const got = run(s.steps).filter(l => l.startsWith('out')).pop().split(' ').slice(1);
    const base = new Set(run([`run ${s.steps.filter(x => x.startsWith('run')).reduce((n, x) => n + Number(x.split(' ')[1]), 0)}`])
      .filter(l => l.startsWith('out')).pop().split(' ').slice(1));
    const seen = got.filter(t => !base.has(t));
    const did = seen.length ? seen.map(tokenWords).join(' + ') : 'nothing';
    if (kc[0] === K.MACRO) {                  /* the binding must start the macro: some step's output appears */
      const m = st.macros[kc[1]];
      const any = new Set([].concat(...m.steps.map(x => macroStepTokens(G7Cfg.parseStep(x)))));
      const ok = seen.some(t => any.has(t));
      res.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} profile ${pi + 1}: ${r.words}${s.words} ${id}${s.after || ''} -> starts M${kc[1] + 1}: ${did}` +
                           (ok ? '' : `  (none of M${kc[1] + 1}'s steps came out: in ${m.mode} it stops when the ${SLOT_WORD[slot]} ` +
                                      `binding ends, and its first step starts at ${Math.min(...m.steps.map(x => x.start))} ms; use mode COMPLETE)`) });
      continue;
    }
    const want = expectTokens(kc);
    const ok = want.every(t => seen.includes(t)) && (want.length > 0 || seen.length === 0);
    res.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} profile ${pi + 1}: ${r.words}${s.words} ${id}${s.after || ''} -> ${did}` +
                         (ok ? '' : `  (expected ${want.map(tokenWords).join(' + ') || 'nothing'})`) });
  }
  return res;
}

/* ---------- macro simulation: the firmware's macro player, tick by tick (cfgsim trace) ---------- */
/* report tokens a step can produce (mouse moves as direction signs) */
function macroStepTokens(kc) {
  if (kc[0] === G7Cfg.MOVE.X || kc[0] === G7Cfg.MOVE.Y) {
    const n = kc[1] > 0x7FFF ? kc[1] - 0x10000 : kc[1];
    return n ? [`m${kc[0] === G7Cfg.MOVE.X ? 'x' : 'y'}:${n > 0 ? '+' : '-'}`] : [];
  }
  return expectTokens(kc);
}
/* trace lines -> [{ t, toks: Set, mx, my, wheel }]; a line's toks hold until the next line */
function parseTrace(lines) {
  return lines.filter(l => l.startsWith('t ')).map(l => {
    const w = l.split(' ');
    const r = { t: Number(w[1]), toks: new Set(), mx: 0, my: 0, wheel: 0 };
    w.slice(2).forEach(x => {
      const m = /^(mx|my|wheel):(-?\d+)$/.exec(x);
      if (m) r[m[1]] += Number(m[2]); else if (x !== '-') r.toks.add(x);
    });
    return r;
  });
}
function stateAt(tr, t) {
  let s = new Set();
  for (const r of tr) { if (r.t > t) break; s = r.toks; }
  return s;
}
const TICK = 10;   /* the firmware's app tick (notes/19); cfgsim runs the same */
const SHORT_MS = 2 * TICK;
const A_IN = BTN.A;
/* A copy of the config with only "Profile 1 · Base · A tap = macro i" in play. */
function macroSimBlob(st, i, mode) {
  const t = clone(st);
  if (mode) t.macros[i].mode = mode;
  t.profiles[0].shifts.forEach(x => { x.trigger = 'NONE'; });
  t.profiles[0].layers[0].A = { tap: `MACRO: M${i + 1}`, hold: 'NONE', dbl: 'NONE', toggle: 'NONE', turbo: false, latch: false };
  return G7Cfg.encode(t).bytes;
}
function traceRun(bytes, steps) { return parseTrace(sim([`blob ${hex(bytes)}`, 'profile 0', ...steps])); }
const moveWord = (dx, dy) => [dx ? `${dx > 0 ? 'right' : 'left'} ${Math.abs(dx)}` : '', dy ? `${dy > 0 ? 'down' : 'up'} ${Math.abs(dy)}` : '']
  .filter(Boolean).join(' and ');
/* trace -> plain timeline lines, totals and per-output press intervals */
function traceEvents(tr) {
  let prev = new Set(), mx = 0, my = 0, wheel = 0, mv0 = -1, mv1 = -1;
  const ev = [], iv = {};
  for (const r of tr) {
    for (const x of r.toks) if (!prev.has(x)) { ev.push(`${r.t} ms: ${tokenWords(x)} down`); (iv[x] = iv[x] || []).push([r.t, null]); }
    for (const x of prev) if (!r.toks.has(x)) { ev.push(`${r.t} ms: ${tokenWords(x)} up`); iv[x][iv[x].length - 1][1] = r.t; }
    if (r.wheel) ev.push(`${r.t} ms: mouse wheel ${r.wheel > 0 ? 'up' : 'down'}${Math.abs(r.wheel) > 1 ? ' x' + Math.abs(r.wheel) : ''}`);
    if (r.mx || r.my) { if (mv0 < 0) mv0 = r.t; mv1 = r.t; mx += r.mx; my += r.my; }
    wheel += r.wheel;
    prev = r.toks;
  }
  if (mv0 >= 0) ev.push(`${mv0}-${mv1} ms: mouse moves ${moveWord(mx, my)} in total`);
  ev.sort((x, y) => parseInt(x, 10) - parseInt(y, 10));
  return { lines: ev, mx, my, wheel, iv, open: [...prev] };
}
/* -> { checks: [{ ok, text }], warnings: [], timeline: [] } for macro i */
function simulateMacro(st, i) {
  const m = st.macros[i], cyc = macroCycle(m), checks = [], warnings = [], timeline = [];
  const tag = `M${i + 1}`;
  /* 1. one full play (as COMPLETE): every step, exact mouse totals, everything released at the end */
  const tr = traceRun(macroSimBlob(st, i, 'COMPLETE'), [`press ${A_IN}`, 'trace 20', `release ${A_IN}`, `trace ${cyc + 60}`]);
  const te = traceEvents(tr), ev = te.lines, mvx = te.mx, mvy = te.my, wh = te.wheel;
  timeline.push(...ev.slice(0, 30));
  if (ev.length > 30) timeline.push(`... (${ev.length - 30} more)`);
  let wantX = 0, wantY = 0, wantW = 0, cursor = false;
  m.steps.forEach((x, k) => {
    const kc = G7Cfg.parseStep(x);
    if (kc[0] === G7Cfg.MOVE.X || kc[0] === G7Cfg.MOVE.Y) {
      const n = kc[1] > 0x7FFF ? kc[1] - 0x10000 : kc[1];
      if (kc[0] === G7Cfg.MOVE.X) wantX += n; else wantY += n;
      return;
    }
    if (kc[0] === K.MSE && kc[1] >= 0x10 && kc[1] <= 0x11) { wantW += kc[1] === 0x10 ? 1 : -1; return; }
    if (kc[0] === K.MSE && kc[1] >= 0x20 && kc[1] <= 0x23) { cursor = true; return; }
    const want = expectTokens(kc);
    const tk = Math.ceil(x.start / TICK) * TICK;
    const at = stateAt(tr, tk);
    const ok = want.every(t => at.has(t));
    if (!ok) checks.push({ ok, text: `FAIL ${tag} step ${k + 1} (${stepWords(x)}) did not come out at ${tk} ms` });
    const main = want.find(t => !t.startsWith('modbit:')) || want[0];
    const again = m.steps.some((y, j) => j !== k && y.action === x.action && y.start < x.start);
    if (ok && again && tk > 0 && stateAt(tr, tk - TICK).has(main)) {
      warnings.push(`${tag} step ${k + 1} (${stepWords(x)}) runs into the ${say(x.action)} before it: there is no ` +
                    `release in between, so it is one long press. Leave at least ${SHORT_MS} ms between them.`);
    }
  });
  const stepsOk = !checks.length;
  if (stepsOk) checks.push({ ok: true, text: `OK   ${tag}: every step comes out at its time` });
  if (!cursor) {
    const ok = mvx === wantX && mvy === wantY;
    if (wantX || wantY || !ok) {
      checks.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} ${tag}: mouse moves ${moveWord(mvx, mvy) || 'nothing'} in total` +
                              (ok ? ' (exactly the steps\' sum)' : `, expected ${moveWord(wantX, wantY) || 'nothing'}`) });
    }
  }
  if (wantW || wh) {
    const ok = wh === wantW;
    const clicks = n => `${Math.abs(n)} click${Math.abs(n) === 1 ? '' : 's'} ${n < 0 ? 'down' : 'up'}`;
    checks.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} ${tag}: mouse wheel ${clicks(wh)}${ok ? '' : `, expected ${clicks(wantW)}`}` });
  }
  const quiet = (tr2, from) => tr2.filter(r => r.t >= from).every(r => r.toks.size === 0 && !r.mx && !r.my && !r.wheel) &&
                               stateAt(tr2, from).size === 0;
  const after = Math.ceil(cyc / TICK) * TICK + TICK;      /* the tick at its end finishes it; the next is free */
  const endOk = quiet(tr, after);
  const left = [...stateAt(tr, tr.length ? tr[tr.length - 1].t : 0)].map(tokenWords).join(' + ');
  checks.push({ ok: endOk, text: `${endOk ? 'OK  ' : 'FAIL'} ${tag}: after its end (${cyc} ms) everything is released` +
                                 (endOk ? '' : `; still sending ${left || 'mouse movement'}`) });
  /* 2. the mode */
  const blob = macroSimBlob(st, i);
  const busy = (tr2, a, b) => tr2.some(r => r.t >= a && r.t < b && (r.toks.size || r.mx || r.my || r.wheel)) || stateAt(tr2, a).size > 0;
  if (m.mode === 'ONCE' && cyc > 20) {
    const t2 = traceRun(blob, [`press ${A_IN}`, 'trace 20', `release ${A_IN}`, 'trace 40']);
    const ok = quiet(t2, 20);
    checks.push({ ok, text: `${ok ? 'OK  ' : 'FAIL'} ${tag} (${m.mode}): released after 20 ms -> it stops at once` });
  } else if (m.mode === 'COMPLETE') {
    checks.push({ ok: true, text: `OK   ${tag} (${m.mode}): a 20 ms tap plays it to the end (the play above)` });
  } else if (m.mode === 'HOLD_LOOP') {
    const t2 = traceRun(blob, [`press ${A_IN}`, `trace ${2 * cyc + 10}`, `release ${A_IN}`, 'trace 40']);
    const rel = Math.ceil((2 * cyc + 10) / TICK) * TICK;
    const again = busy(t2, cyc, 2 * cyc), stop = quiet(t2, rel);
    checks.push({ ok: again, text: `${again ? 'OK  ' : 'FAIL'} ${tag} (${m.mode}): held -> it plays again after ${cyc} ms` });
    checks.push({ ok: stop, text: `${stop ? 'OK  ' : 'FAIL'} ${tag} (${m.mode}): released -> it stops at once` });
  } else if (m.mode === 'TOGGLE_LOOP') {
    const t2 = traceRun(blob, [`press ${A_IN}`, 'trace 20', `release ${A_IN}`, `trace ${2 * cyc}`,
                               `press ${A_IN}`, 'trace 20', `release ${A_IN}`, 'trace 40']);
    const p2 = 20 + Math.ceil(2 * cyc / TICK) * TICK;
    const again = busy(t2, cyc, 2 * cyc), stop = quiet(t2, p2);
    checks.push({ ok: again, text: `${again ? 'OK  ' : 'FAIL'} ${tag} (${m.mode}): pressed once -> it keeps playing (again after ${cyc} ms)` });
    checks.push({ ok: stop, text: `${stop ? 'OK  ' : 'FAIL'} ${tag} (${m.mode}): pressed again -> it stops at once` });
  }
  return { checks, warnings, timeline };
}

/* ---------- edits ---------- */
function editError(i, msg) { return `edit ${i + 1}: ${msg}`; }
function suggest(action) {
  const all = [];
  Object.keys(BTN).forEach(k => all.push('PAD: ' + k));
  Object.keys(G7Cfg.PAD_EXTRA).forEach(k => all.push('PAD: ' + k));
  Object.keys(G7Cfg.KBD_NAMED).forEach(k => all.push('KBD: ' + k));
  Object.keys(G7Cfg.MSE).forEach(k => all.push('MSE: ' + k));
  Object.keys(G7Cfg.MEDIA).forEach(k => all.push((G7Cfg.MEDIA[k][0] === K.KBD ? 'KBD: ' : 'MEDIA: ') + k));
  const SYN = { CONTROL: 'CTRL', COMMAND: 'CMD', ESCAPE: 'ESC', WINDOWS: 'WIN', SUPER: 'GUI', META: 'GUI',
                SPACEBAR: 'SPACE', VOLUME: 'VOL', PRINT: 'PRTSC', SCREENSHOT: 'PRTSC', BACKTICK: 'GRAVE',
                SCROLL: 'WHEEL', LEFTCLICK: 'LEFT CLICK', RIGHTCLICK: 'RIGHT CLICK' };
  const words = String(action).toUpperCase().replace(/^[A-Z]+:\s*/, '').split(/[^A-Z0-9]+/)
    .filter(w => w.length > 1).map(w => SYN[w] || w);
  const hits = all.filter(a => words.some(w => a.includes(w))).slice(0, 8);
  return hits.length ? ` Close names: ${hits.join(', ')}.` : ' Run `g7-config vocab` for every valid name.';
}
const KEYS = {
  bind: ['profile', 'layer', 'input', 'slot', 'action'], unbind: ['profile', 'layer', 'input', 'slot'],
  inherit: ['profile', 'layer', 'input'], disable: ['profile', 'layer', 'input'],
  flags: ['profile', 'layer', 'input', 'turbo', 'latch'], shift: ['profile', 'set', 'trigger', 'mode'],
  gyro: ['profile', 'mode', 'act', 'btn', 'space', 'p1', 'p2', 'p3', 'p4', 'p5', 'p6', 'invX', 'invY'],
  default_profile: ['profile'],
  macro: ['macro', 'name', 'mode', 'length', 'steps'], macro_clear: ['macro']
};
const OPTIONAL = { flags: ['turbo', 'latch'], shift: ['trigger', 'mode'],
                   gyro: ['mode', 'act', 'btn', 'space', 'p1', 'p2', 'p3', 'p4', 'p5', 'p6', 'invX', 'invY'],
                   macro: ['name', 'mode', 'length', 'steps'] };
const GLOBAL_OPS = ['macro', 'macro_clear'];     /* macros belong to no profile */
const STEP_KEYS = ['action', 'start', 'dur', 'lane'];
const msOk = v => Number.isInteger(v) && v >= 0 && v <= 65535;
/* -> [canonical steps] or an error string */
function checkSteps(steps) {
  if (!Array.isArray(steps)) return 'steps must be an array of {"action","start","dur"}';
  if (steps.length > G7Cfg.MACRO_STEPS) return `a macro holds at most ${G7Cfg.MACRO_STEPS} steps (got ${steps.length})`;
  const out = [];
  for (let k = 0; k < steps.length; k++) {
    const x = steps[k];
    if (!x || typeof x !== 'object') return `step ${k + 1} is not an object`;
    const extra = Object.keys(x).filter(f => !STEP_KEYS.includes(f));
    if (extra.length) return `step ${k + 1} does not take ${extra.join(', ')} (takes action, start, dur)`;
    if (typeof x.action !== 'string') return `step ${k + 1} needs an action, e.g. "KBD: E" or "MSE: DY +18"`;
    if (!msOk(x.start) || !msOk(x.dur)) return `step ${k + 1}: start and dur are whole ms 0-65535`;
    const a = x.action.trim();
    if (!/^[A-Za-z]+:/.test(a) && !/^D[XY]\s*[+-]?\d+/i.test(a)) {
      return `step ${k + 1}: write the action with its kind, e.g. "KBD: ${a}" (KBD, PAD, MSE or MEDIA)`;
    }
    try {
      out.push(normStep({ action: a, start: x.start, dur: x.dur, lane: x.lane }));
    } catch (e) {
      return `step ${k + 1} action ${JSON.stringify(x.action)}: ${e.message}.${/^\s*MACRO:|^\s*SHIFT:|^\s*SYS:/i.test(a) ? '' : suggest(a)}`;
    }
  }
  return out;
}

function applyEdits(st, edits) {
  const errors = [], touched = new Set(), gyroTouched = new Set(), shiftTouched = new Set(), macrosTouched = new Set();
  if (!Array.isArray(edits)) return { errors: ['the edits file must be a JSON array of edit objects'], touched, gyroTouched, shiftTouched, macrosTouched };
  edits.forEach((e, i) => {
    const bad = m => errors.push(editError(i, m));
    if (!e || typeof e !== 'object' || !(e.op in KEYS)) return bad(`unknown op ${JSON.stringify(e && e.op)}; ops: ${Object.keys(KEYS).join(', ')}`);
    const allowed = ['op', ...KEYS[e.op]];
    const extra = Object.keys(e).filter(k => !allowed.includes(k));
    if (extra.length) return bad(`${e.op} does not take ${extra.join(', ')} (takes ${KEYS[e.op].join(', ')})`);
    const missing = KEYS[e.op].filter(k => !(OPTIONAL[e.op] || []).includes(k) && e[k] === undefined);
    if (missing.length) return bad(`${e.op} needs ${missing.join(', ')}`);
    if (GLOBAL_OPS.includes(e.op)) {
      if (!Number.isInteger(e.macro) || e.macro < 1 || e.macro > 8) return bad(`macro ${JSON.stringify(e.macro)}: use 1-8 (M1-M8)`);
      const mi = e.macro - 1;
      st.macros = st.macros || Array.from({ length: 8 }, blankMacro);
      if (e.op === 'macro_clear') { st.macros[mi] = blankMacro(); macrosTouched.add(mi); return undefined; }
      const m = clone(st.macros[mi]);
      if (e.name !== undefined) {
        if (typeof e.name !== 'string' || !/^[\x20-\x7E]{0,16}$/.test(e.name)) return bad('name: up to 16 plain characters (letters, digits, spaces, punctuation)');
        m.name = e.name;
      }
      if (e.mode !== undefined) {
        if (!MMODES.includes(e.mode)) return bad(`mode ${JSON.stringify(e.mode)}: use ${MMODES.join(', ')}`);
        m.mode = e.mode;
      }
      if (e.length !== undefined) {
        if (!msOk(e.length)) return bad('length: whole ms 0-65535 (0 = right after the last step)');
        m.length = e.length;
      }
      if (e.steps !== undefined) {
        const r = checkSteps(e.steps);
        if (typeof r === 'string') return bad(r);
        m.steps = r;
      }
      st.macros[mi] = m;
      macrosTouched.add(mi);
      return undefined;
    }
    if (!Number.isInteger(e.profile) || e.profile < 1 || e.profile > st.profiles.length) {
      return bad(`profile ${JSON.stringify(e.profile)} does not exist; the controller has profiles 1-${st.profiles.length}`);
    }
    const pi = e.profile - 1, p = st.profiles[pi];
    let li = 0, id = null;
    if ('layer' in e) {
      const m = /^\s*(base|shift\s*([1-4]))\s*$/i.exec(String(e.layer));
      if (!m) return bad(`layer ${JSON.stringify(e.layer)}: use "Base" or "Shift 1".."Shift 4"`);
      li = m[2] ? Number(m[2]) : 0;
    }
    if ('input' in e) {
      id = String(e.input).toUpperCase();
      if (!(id in BTN)) return bad(`input ${JSON.stringify(e.input)}: use one of ${INPUTS.join(', ')}`);
    }
    const cell = id ? p.layers[li][id] : null;
    switch (e.op) {
      case 'bind': case 'unbind': {
        if (!SLOTS.includes(e.slot)) return bad(`slot ${JSON.stringify(e.slot)}: use ${SLOTS.join(', ')}`);
        let a = 'NONE';
        if (e.op === 'bind') {
          try { a = canon(e.action); } catch (err) {
            return bad(`action ${JSON.stringify(e.action)}: ${err.message}.` +
                       (/^\s*MACRO:/i.test(e.action) ? ' Macros are "MACRO: M1" .. "MACRO: M8".' : suggest(e.action)));
          }
          if (/^SHIFT:/.test(a)) return bad('use the "shift" op to give a shift layer its button, not a SHIFT action');
        }
        cell[e.slot] = a;
        touched.add(`${pi}|${li}|${id}`);
        break;
      }
      case 'inherit':
        if (li === 0) return bad('"inherit" is for Shift layers (Base has nothing to inherit from)');
        SLOTS.forEach(a => { cell[a] = 'NONE'; }); cell.turbo = cell.latch = false;
        touched.add(`${pi}|${li}|${id}`);
        break;
      case 'disable':
        SLOTS.forEach(a => { cell[a] = 'NONE'; }); cell.tap = canon('PAD: DISABLED'); cell.turbo = cell.latch = false;
        touched.add(`${pi}|${li}|${id}`);
        break;
      case 'flags':
        for (const f of ['turbo', 'latch']) {
          if (e[f] === undefined) continue;
          if (typeof e[f] !== 'boolean') return bad(`${f} must be true or false`);
          cell[f] = e[f];
        }
        touched.add(`${pi}|${li}|${id}`);
        break;
      case 'shift': {
        if (!Number.isInteger(e.set) || e.set < 1 || e.set > 4) return bad('set must be 1-4');
        const s = p.shifts[e.set - 1];
        if (e.mode !== undefined && !['HOLD', 'TOGGLE'].includes(e.mode)) return bad('mode must be "HOLD" or "TOGGLE"');
        let trig = s.trigger;
        if (e.trigger !== undefined) {
          trig = String(e.trigger).toUpperCase();
          if (trig !== 'NONE' && !(trig in BTN)) return bad(`trigger ${JSON.stringify(e.trigger)}: use an input id or "NONE"`);
          const other = p.shifts.find(x => x !== s && x.trigger === trig && trig !== 'NONE');
          if (other) return bad(`${trig} is already the button for Shift ${other.id}`);
        }
        const tagRe = new RegExp(`^SHIFT: SET ${e.set} `);
        if (s.trigger !== 'NONE' && tagRe.test(p.layers[0][s.trigger].tap)) {    /* old button: back to itself */
          p.layers[0][s.trigger].tap = canon('PAD: ' + s.trigger);
          touched.add(`${pi}|0|${s.trigger}`);
        }
        s.trigger = trig;
        if (e.mode !== undefined) s.mode = e.mode;
        if (trig !== 'NONE') {                                   /* the workbench labels it the same way */
          p.layers[0][trig].tap = `SHIFT: SET ${e.set} (${s.mode})`;
          touched.add(`${pi}|0|${trig}`);
        }
        shiftTouched.add(`${pi}|${e.set}`);
        break;
      }
      case 'gyro': {
        p.gyro = Object.assign(clone(GYRO_DEFAULT), p.gyro || {});
        const enums = { mode: GMODE, act: GACT, space: GSPACE };
        for (const f of Object.keys(enums)) {
          if (e[f] === undefined) continue;
          if (!(e[f] in enums[f])) return bad(`gyro ${f} ${JSON.stringify(e[f])}: use ${Object.keys(enums[f]).join(', ')}`);
          p.gyro[f] = e[f];
        }
        if (e.btn !== undefined) {
          const b = String(e.btn).toUpperCase();
          if (b !== 'NONE' && !(b in BTN)) return bad(`gyro btn ${JSON.stringify(e.btn)}: use an input id or "NONE"`);
          p.gyro.btn = b;
        }
        for (const f of ['p1', 'p2', 'p3', 'p4', 'p5', 'p6']) {
          if (e[f] === undefined) continue;
          if (!Number.isInteger(e[f]) || e[f] < 0 || e[f] > 255) return bad(`gyro ${f} must be a whole number 0-255`);
          p.gyro[f] = e[f];
        }
        for (const f of ['invX', 'invY']) {
          if (e[f] === undefined) continue;
          if (typeof e[f] !== 'boolean') return bad(`gyro ${f} must be true or false`);
          p.gyro[f] = e[f];
        }
        gyroTouched.add(pi);
        break;
      }
      case 'default_profile':
        st.activeProfile = pi;
        break;
      default: break;
    }
  });
  return { errors, touched, gyroTouched, shiftTouched, macrosTouched };
}

/* Facts the user should know about the new config; errors block the plan. */
function review(st, res) {
  const errors = [], warnings = [];
  for (const key of res.touched) {
    const [pi, li, id] = key.split('|').map((v, n) => (n < 2 ? Number(v) : v));
    const p = st.profiles[pi], c = p.layers[li][id], where = `Profile ${pi + 1} · ${LAYERS[li]} · ${id}`;
    const trigOf = p.shifts.find(s => s.trigger === id);
    const onlyTag = li === 0 && trigOf && SLOTS.every(a => (a === 'tap' ? /^SHIFT:/.test(c.tap) : c[a] === 'NONE'));
    if (trigOf && cellUsed(c) && !onlyTag && li === 0) {
      errors.push(`${where}: ${id} is the button for Shift ${trigOf.id}, and the firmware ignores its Base bindings ` +
                  `(g7_remap.c is_shift_key). To have it send something while it holds Shift ${trigOf.id}, bind it in ` +
                  `Shift ${trigOf.id} (tap); or give Shift ${trigOf.id} another button first (op "shift").`);
    } else if (trigOf && cellUsed(c) && li === trigOf.id) {
      if (SLOTS.some(a => a !== 'tap' && c[a] !== 'NONE')) {
        errors.push(`${where}: in its own layer a shift button only has a tap binding, held for as long as the button ` +
                    `is held. Use slot "tap".`);
      } else {
        warnings.push(`${where}: holding ${id} now sends ${say(c.tap)} for as long as it is held, and turns ` +
                      `Shift ${trigOf.id} on as before.`);
      }
    } else if (trigOf && cellUsed(c) && li > 0) {
      warnings.push(`${where}: ${id} is also the Shift ${trigOf.id} button. Pressed while ${LAYERS[li]} is already on, ` +
                    `it does this binding instead; pressed first, it turns Shift ${trigOf.id} on as before.`);
    }
    if (li > 0 && cellUsed(c)) {
      if (!reach(p, li)) warnings.push(`${where}: nothing turns ${LAYERS[li]} on in profile ${pi + 1}, so this binding is never used. Give it a button with op "shift".`);
      const b = p.layers[0][id];
      const lost = SLOTS.filter(a => c[a] === 'NONE' && b[a] !== 'NONE');
      if (lost.length) {
        warnings.push(`${where}: while ${LAYERS[li]} is on, ${id} uses only what is set in ${LAYERS[li]}; its Base ` +
                      `${lost.map(a => `${SLOT_WORD[a]} (${say(b[a])})`).join(', ')} will not happen there.`);
      }
    }
    if (c.tap !== 'NONE' && (c.hold !== 'NONE' || c.dbl !== 'NONE')) {
      warnings.push(`${where}: because it also has a ${c.hold !== 'NONE' ? 'hold' : 'double-tap'} binding, the tap is sent ` +
                    `when the button is released (as a ${PULSE_MS} ms press), not while it is held.`);
    }
    for (const a of SLOTS) {
      const why = riskyCombo(c[a]);
      if (why) warnings.push(`${where} · ${a}: ${say(c[a])}: ${why}. Pick another key unless that is what you want.`);
    }
    if (c.toggle !== 'NONE' && SLOTS.some(a => a !== 'toggle' && c[a] !== 'NONE')) {
      warnings.push(`${where}: every press of ${id} also switches its toggle binding (${say(c.toggle)}) on or off, ` +
                    'including presses meant as a tap, hold or double tap.');
    }
    if ((id === 'LT' || id === 'RT') && cellUsed(c) && !(c.tap === `PAD: ${id}` && SLOTS.slice(1).every(a => c[a] === 'NONE') && !c.turbo && !c.latch)) {
      warnings.push(`${where}: the trigger becomes an on/off button here; its gradual (analog) value is not sent.`);
    }
    if (p.gyro && p.gyro.btn === id && ['HOLD_ENABLE', 'TOGGLE'].includes(p.gyro.act) && cellUsed(c) && !/^SHIFT:/.test(c.tap)) {
      warnings.push(`${where}: ${id} is also the gyro button in profile ${pi + 1} (gyro ${p.gyro.act}).`);
    }
    SLOTS.forEach(a => {
      const mi = macroOf(c[a]);
      if (mi < 0) return;
      const m = (st.macros || [])[mi] || blankMacro();
      if (!m.steps.length) {
        errors.push(`${where} ${SLOT_WORD[a]}: M${mi + 1} has no steps, so the button would do nothing. Define it first ` +
                    `(op "macro"), or bind another action.`);
        return;
      }
      if (a === 'tap' && m.mode === 'ONCE' && (c.hold !== 'NONE' || c.dbl !== 'NONE') && macroCycle(m) > PULSE_MS) {
        warnings.push(`${where}: the tap here is a ${PULSE_MS} ms pulse sent on release (the button also has a ` +
                      `${c.hold !== 'NONE' ? 'hold' : 'double-tap'} binding), and M${mi + 1} is ONCE, which stops when its binding ends: ` +
                      `only its first ${PULSE_MS} ms will play. Mode COMPLETE plays all of it.`);
      }
      if (a === 'toggle' && m.mode === 'TOGGLE_LOOP') {
        warnings.push(`${where}: a toggle binding is on from one press to the next, and TOGGLE_LOOP flips on every start, ` +
                      `so M${mi + 1} would need three presses to stop. Use mode HOLD_LOOP: it repeats while the toggle is on.`);
      }
    });
  }
  const mt = new Set(res.macrosTouched || []);
  for (const mi of mt) {
    const m = st.macros[mi], tag = `M${mi + 1}`, uses = macroUses(st, mi);
    if (!m.steps.length) {
      if (uses.length) warnings.push(`${tag} is now empty but still bound (${uses.map(u => u.text).join('; ')}): those do nothing.`);
      continue;
    }
    if (!uses.length) warnings.push(`${tag} is not bound to any button yet (bind it with op "bind", action "MACRO: ${tag}").`);
    m.steps.forEach((x, k) => {
      const kc = G7Cfg.parseStep(x);
      const amount = kc[0] === G7Cfg.MOVE.X || kc[0] === G7Cfg.MOVE.Y || (kc[0] === K.MSE && kc[1] >= 0x10 && kc[1] <= 0x11);
      if (!amount && x.dur < SHORT_MS) {
        warnings.push(`${tag} step ${k + 1} (${stepWords(x)}) is shorter than ${SHORT_MS} ms: the controller sends ` +
                      `one ${TICK} ms report for it, which a busy Bluetooth link can skip. ${SHORT_MS} ms or more is safe.`);
      }
    });
    if (m.length && m.length < macroEnd(m)) {
      warnings.push(`${tag}: its length ${m.length} ms is shorter than its steps (${macroEnd(m)} ms), so it ` +
                    `${m.mode.endsWith('LOOP') ? 'repeats every' : 'lasts'} ${macroEnd(m)} ms.`);
    }
    if (m.mode.endsWith('LOOP')) {
      const cyc = macroCycle(m);
      const held = m.steps.filter(x => x.start + Math.max(1, x.dur) >= cyc && !/^MSE: D[XY]/.test(x.action));
      const both = held.filter(x => m.steps.some(y => y.start < TICK && y.action === x.action));
      if (both.length) {
        warnings.push(`${tag}: ${say(both[0].action)} is still down at the end of each repeat and pressed again at its ` +
                      `start, so it is never released between repeats. Set a longer length (e.g. ${cyc + SHORT_MS} ms) to leave a gap.`);
      }
    }
  }
  for (const key of res.shiftTouched || []) {
    const [pi, set] = key.split('|').map(Number);
    const p = st.profiles[pi], trig = p.shifts[set - 1].trigger;
    if (trig === 'NONE') continue;
    const dead = [];
    p.layers.forEach((L, li) => SLOTS.forEach(a => {
      const v = L[trig][a];
      if (v !== 'NONE' && !(li === 0 && a === 'tap' && /^SHIFT:/.test(v))) dead.push(`${LAYERS[li]} ${SLOT_WORD[a]} (${say(v)})`);
    }));
    if (dead.length) {
      warnings.push(`Profile ${pi + 1}: ${trig} is now the Shift ${set} button, so the firmware ignores its other ` +
                    `bindings: ${dead.join(', ')}.`);
    }
  }
  for (const pi of res.gyroTouched) {
    const g = st.profiles[pi].gyro;
    for (const f of Object.keys(GYRO_RANGE)) {
      const [lo, hi] = GYRO_RANGE[f];
      if (g[f] < lo || g[f] > hi) warnings.push(`Profile ${pi + 1} gyro ${f}=${g[f]} is outside the workbench's slider range ${lo}-${hi}.`);
    }
    if (['HOLD_ENABLE', 'TOGGLE'].includes(g.act) && g.btn === 'NONE') warnings.push(`Profile ${pi + 1}: gyro ${g.act} needs a button (btn), and has none.`);
  }
  return { errors, warnings };
}

/* ---------- plain-language description and diff ---------- */
function describeCell(c) {
  const parts = SLOTS.filter(a => c[a] !== 'NONE').map(a => `${SLOT_WORD[a]}: ${say(c[a])}`);
  if (c.turbo) parts.push('turbo');
  if (c.latch) parts.push('latch');
  return parts.join(' · ');
}
function describeGyro(g) {
  g = g || GYRO_DEFAULT;
  if (g.mode === 'OFF') return 'off';
  const btn = g.btn !== 'NONE' ? ` button ${g.btn}` : '';
  return `${g.mode}, ${g.act}${btn}, space ${g.space}, p1=${g.p1} p2=${g.p2} p3=${g.p3} p4=${g.p4} p5=${g.p5} p6=${g.p6}` +
         `${g.invX ? ', invert X' : ''}${g.invY ? ', invert Y' : ''}`;
}
function describe(st, only) {
  const out = [`Starts in profile ${st.activeProfile + 1} of ${st.profiles.length}.`];
  st.profiles.forEach((p, pi) => {
    if (only !== undefined && only !== pi) return;
    out.push('', `Profile ${pi + 1}`);
    const sh = p.shifts.map(s => `Shift ${s.id}: ${s.trigger === 'NONE' ? 'no button' : `${s.mode === 'HOLD' ? 'hold' : 'press (on/off)'} ${label(s.trigger)}`}`);
    out.push('  Shift layers: ' + sh.join('; '));
    out.push('  Gyro: ' + describeGyro(p.gyro));
    p.layers.forEach((L, li) => {
      const rows = INPUTS.filter(id => li === 0 || cellUsed(L[id])).map(id => {
        const c = L[id];
        if (p.shifts.some(s => s.trigger === id) && li === 0) return `    ${label(id)}: shift button (${say(c.tap)})`;
        return `    ${label(id)}: ${cellUsed(c) ? describeCell(c) : 'nothing'}`;
      });
      if (li === 0) out.push('  Base:', ...rows);
      else if (rows.length) out.push(`  ${LAYERS[li]} (other inputs use Base):`, ...rows);
      else out.push(`  ${LAYERS[li]}: no changes from Base`);
    });
  });
  const ms = (st.macros || []).map((m, i) => ({ m, i })).filter(x => x.m.steps.length || x.m.name);
  out.push('', 'Macros (shared by all profiles; the controller steps every 10 ms):');
  if (!ms.length) out.push('  none (M1-M8 are empty)');
  ms.forEach(({ m, i }) => {
    const uses = macroUses(st, i);
    out.push('  ' + describeMacro(m, i), `    bound: ${uses.length ? uses.map(u => u.text).join('; ') : 'nowhere'}`);
  });
  return out.join('\n');
}
function changedMacros(a, b) {
  const out = [];
  for (let i = 0; i < 8; i++) {
    const ma = (a.macros || [])[i] || blankMacro(), mb = (b.macros || [])[i] || blankMacro();
    if (JSON.stringify(ma) !== JSON.stringify(mb)) out.push(i);
  }
  return out;
}
function changedCells(a, b) {
  const keys = [];
  b.profiles.forEach((pb, pi) => pb.layers.forEach((L, li) => INPUTS.forEach(id => {
    const ca = a.profiles[pi] ? a.profiles[pi].layers[li][id] : null;
    if (!ca || JSON.stringify(ca) !== JSON.stringify(L[id])) keys.push(`${pi}|${li}|${id}`);
  })));
  return keys;
}
function diff(a, b) {
  const out = [];
  if (a.activeProfile !== b.activeProfile) out.push(`Starting profile: ${a.activeProfile + 1} -> ${b.activeProfile + 1}`);
  b.profiles.forEach((pb, pi) => {
    const pa = a.profiles[pi];
    pb.shifts.forEach((s, k) => {
      const o = pa.shifts[k];
      if (o.trigger !== s.trigger || o.mode !== s.mode) {
        const d = x => (x.trigger === 'NONE' ? 'no button' : `${x.mode === 'HOLD' ? 'hold' : 'press'} ${label(x.trigger)}`);
        out.push(`Profile ${pi + 1} · Shift ${s.id} button: ${d(o)} -> ${d(s)}`);
      }
    });
    pb.layers.forEach((L, li) => INPUTS.forEach(id => {
      const cb = L[id], ca = pa.layers[li][id];
      const where = `Profile ${pi + 1} · ${LAYERS[li]} · ${label(id)}`;
      const inheritA = li > 0 && !cellUsed(ca), inheritB = li > 0 && !cellUsed(cb);
      if (inheritA !== inheritB && li > 0) {
        const base = `uses Base (${describeCell(pb.layers[0][id]) || 'nothing'})`;
        out.push(`${where}: ${inheritA ? base : describeCell(ca)} -> ${inheritB ? base : describeCell(cb)}`);
        return;
      }
      SLOTS.forEach(s => { if (ca[s] !== cb[s]) out.push(`${where} · ${SLOT_WORD[s]}: ${say(ca[s])} -> ${say(cb[s])}`); });
      ['turbo', 'latch'].forEach(f => { if (ca[f] !== cb[f]) out.push(`${where} · ${f}: ${ca[f] ? 'on' : 'off'} -> ${cb[f] ? 'on' : 'off'}`); });
    }));
    const ga = pa.gyro || GYRO_DEFAULT, gb = pb.gyro || GYRO_DEFAULT;
    Object.keys(GYRO_DEFAULT).forEach(f => { if (ga[f] !== gb[f]) out.push(`Profile ${pi + 1} · gyro ${f}: ${ga[f]} -> ${gb[f]}`); });
  });
  changedMacros(a, b).forEach(i => {
    const ma = (a.macros || [])[i] || blankMacro(), mb = (b.macros || [])[i] || blankMacro();
    out.push(`Macro: ${describeMacro(ma, i)}`, `    -> ${describeMacro(mb, i)}`);
  });
  return out;
}

/* ---------- the controller's USB console ---------- */
const JAM = 'The controller stopped answering over USB. Unplug its USB-C cable, wait 3 seconds, plug it back in, and try again.';
class Console {
  static findPort(explicit) {
    if (explicit) return explicit;
    if (process.platform === 'win32') throw new UserError('On Windows, pass --port (this tool has only been tested on macOS).');
    const c = fs.readdirSync('/dev').filter(n => n.startsWith('cu.usbmodemG7PRO')).sort();
    if (!c.length) throw new UserError('The controller is not connected by USB cable (no /dev/cu.usbmodemG7PRO*). Plug it in and turn it on.');
    return '/dev/' + c[0];
  }
  static async open(explicit) {
    const port = Console.findPort(explicit);
    const con = new Console();
    try {
      con.fd = fs.openSync(port, fs.constants.O_RDWR | fs.constants.O_NOCTTY);
    } catch (e) {
      if (e.code === 'EBUSY' || e.code === 'EACCES' || e.code === 'EPERM') {
        throw new UserError('Another program is using the controller\'s USB console, most likely the workbench. ' +
                            'Click Disconnect in the workbench (or close its tab) and try again.');
      }
      throw e;
    }
    con.rs = new tty.ReadStream(con.fd);
    con.rs.setRawMode(true);
    con.buf = '';
    con.waiters = [];
    con.log = [];
    con.rs.on('data', d => con.onData(d));
    con.rs.on('error', () => {});
    await new Promise(r => setTimeout(r, 400));        /* opening drains the device log; ignore it */
    con.waiters = [];
    return con;
  }
  onData(d) {
    this.buf += d.toString('latin1');
    let i;
    while ((i = this.buf.indexOf('\n')) >= 0) {
      const line = this.buf.slice(0, i).replace(/\r$/, '');
      this.buf = this.buf.slice(i + 1);
      if (!line.includes('cfg:')) continue;           /* only config lines are looked at or logged */
      this.log.push('< ' + line);
      if (this.tap && /cfg: [ot] /.test(line)) this.tap.push(line);
      if (/cfg: err /.test(line) && this.waiters.length) {
        const w = this.waiters.shift(); clearTimeout(w.timer);
        w.reject(new UserError(`The controller refused the command: ${line.replace(/^.*?cfg:/, 'cfg:')}`));
        continue;
      }
      const w = this.waiters.find(x => x.re.test(line) || (x.fail && x.fail.test(line)));
      if (!w) continue;
      this.waiters.splice(this.waiters.indexOf(w), 1);
      clearTimeout(w.timer);
      if (w.fail && w.fail.test(line)) w.reject(new UserError(`The controller reported: ${line.replace(/^.*?cfg:/, 'cfg:')}`));
      else w.resolve(w.re.exec(line));
    }
  }
  wait(re, ms = 4000, fail) {
    return new Promise((resolve, reject) => {
      const w = { re, fail, resolve, reject };
      w.timer = setTimeout(() => { const k = this.waiters.indexOf(w); if (k >= 0) this.waiters.splice(k, 1); reject(new UserError(JAM)); }, ms);
      this.waiters.push(w);
    });
  }
  send(cmd) {
    if (!/^cfg( |$)/.test(cmd)) throw new Error(`refusing to send a non-cfg command: ${cmd}`);
    this.log.push('> ' + cmd);
    fs.writeSync(this.fd, cmd + '\r\n');
  }
  async ask(cmd, re, ms, fail) { const p = this.wait(re, ms, fail); this.send(cmd); return p; }
  async status() {
    const m = await this.ask('cfg', /cfg: src=(\w+) len=(\d+) crc=([0-9a-f]+) prof=(\d+)\/(\d+).* busy=(\d+)/);
    return { src: m[1], len: Number(m[2]), crc: m[3], prof: Number(m[4]), nprof: Number(m[5]), busy: m[6] === '1' };
  }
  /* -> { status, bytes|null } (null: no stored config, the controller runs its defaults) */
  async read() {
    const st = await this.status();
    if (st.src === 'none' || st.len === 0) return { status: st, bytes: null };
    const out = new Uint8Array(st.len);
    for (let off = 0; off < st.len; off += 128) {
      const n = Math.min(4, Math.ceil((st.len - off) / 32));
      const waits = [];
      for (let l = 0; l < n; l++) waits.push(this.wait(new RegExp(`cfg: r ${off + 32 * l} ([0-9a-f]+)`)));
      this.send(`cfg read ${off}`);
      (await Promise.all(waits)).forEach((m, l) => {
        const b = unhex(m[1]);
        out.set(b.subarray(0, Math.min(b.length, st.len - off - 32 * l)), off + 32 * l);
      });
    }
    if (crcOf(out) !== st.crc || G7Cfg.crc16(out, 8, out.length).toString(16).padStart(4, '0') !== st.crc) {
      throw new UserError('The config read from the controller does not match its CRC. Try again.');
    }
    return { status: st, bytes: out };
  }
  async writeAndSave(bytes) {
    const st = await this.status();
    if (st.busy) throw new UserError('The controller is busy with another config change. Wait a few seconds and try again.');
    const lines = G7Cfg.toLines(bytes);
    await this.ask(lines[0], /cfg: begin \d+/);
    for (const l of lines.slice(1, -1)) await this.ask(l, new RegExp(`cfg: ok ${l.split(' ')[2]}\\b`));
    const s = await this.ask('cfg end', /cfg: staged len=(\d+) crc=([0-9a-f]+) rc=(-?\d+)/);
    if (Number(s[3]) <= 0) throw new UserError(`The controller rejected the config (rc=${s[3]}: ${FW_ERR[s[3]] || '?'}). Nothing was saved.`);
    if (s[2] !== crcOf(bytes)) throw new UserError(`CRC mismatch after sending (sent ${crcOf(bytes)}, controller has ${s[2]}). Nothing was saved.`);
    await this.ask('cfg commit', /cfg: commit ok len=(\d+) crc=([0-9a-f]+)/, 20000, /cfg: commit FAILED/);
  }
  async clearSaved() {
    await this.ask('cfg clear', /cfg: clear rc=(-?\d+)/, 20000);
  }
  close() {
    try { this.rs.setRawMode(false); } catch (e) { /* closed */ }
    try { this.rs.destroy(); } catch (e) { /* closed */ }
    try { fs.closeSync(this.fd); } catch (e) { /* closed */ }
    fs.mkdirSync(STATE, { recursive: true });
    fs.appendFileSync(path.join(STATE, 'console.log'),
      `--- ${new Date().toISOString()}\n` + this.log.join('\n') + '\n');
  }
}

async function withConsole(opts, fn) {
  const con = await Console.open(opts.port);
  try { return await fn(con); } finally { con.close(); }
}
/* -> { bytes|null, store, source } */
async function loadCurrent(opts) {
  if (opts.from) {
    const bytes = new Uint8Array(fs.readFileSync(opts.from));
    return { bytes, store: storeFromBlob(bytes), source: `file ${opts.from}` };
  }
  return withConsole(opts, async con => {
    const { status, bytes } = await con.read();
    const where = status.src === 'ram' ? 'running on the controller, NOT saved (a workbench preview)' : 'saved on the controller';
    if (!bytes) return { bytes: null, store: identityStore(), source: 'the controller (no stored config: built-in defaults)', status };
    return { bytes, store: storeFromBlob(bytes), source: `the controller (${bytes.length} bytes, CRC ${status.crc}, ${where})`, status };
  });
}

/* ---------- commands ---------- */
function cmdVocab() {
  const kbdNamed = Object.keys(G7Cfg.KBD_NAMED).filter(k => G7Cfg.KBD_NAMED[k] <= 0xFF);
  const shifted = Object.keys(G7Cfg.KBD_NAMED).filter(k => G7Cfg.KBD_NAMED[k] > 0xFF);
  const gyroDoc = (/\/\* Per-profile settings[\s\S]*?\*\//.exec(fwHeader('g7_gyro.h')) || ['(see include/g7_gyro.h)'])[0];
  const byValue = o => Object.keys(o).sort((a, b) => o[a] - o[b]);
  const docList = (o, prefix) => {
    const docs = enumDocs('g7_gyro.h', prefix);
    return byValue(o).map((n, i) => `    ${n}: ${docs[i] ? docs[i][1] : ''}`).join('\n');
  };
  console.log(`G7 Pro config vocabulary (from tools/g7-workbench/g7cfg.js and impl/g7pro-fw/include)

PROFILES: numbered from 1; \`show\` says how many the controller has.

LAYERS: "Base", "Shift 1" .. "Shift 4".
  A Shift layer is on while its button is held (HOLD) or after its button is pressed (TOGGLE).
  If several are on, the highest number wins.  The layer is fixed when an input is pressed.
  In a Shift layer, an input with NO binding there uses its Base bindings; an input with ANY
  binding there uses ONLY that layer's bindings (its other Base slots do not happen).
  A shift button does nothing else, except: bound (tap) in its OWN Shift layer, it sends that while
  held (L4 = Shift 2 holding Ctrl+Alt); bound in ANOTHER Shift layer, pressed while that layer is
  already on, it does that binding instead (hold R4 = Shift 1, then L4 = left click). Its Base
  bindings are ignored.

INPUTS (id: name):
${INPUTS.map(id => `  ${id}: ${LABEL[id]}`).join('\n')}

SLOTS: tap | hold (held longer than ${HOLD_MS} ms) | dbl (second press within ${DBL_MS} ms) | toggle (press = on, press again = off)
  With hold or dbl set, a tap is sent on release, as a ${PULSE_MS} ms press.
FLAGS per input per layer: turbo (while active, pulses on/off: one ${TURBO_MS} ms cycle, ${1000 / TURBO_MS} per second), latch (each activation flips it on/off)

ACTIONS ("DOMAIN: NAME"; "NONE" = no binding):
  PAD:   ${Object.keys(BTN).join(', ')}
         ${Object.keys(G7Cfg.PAD_EXTRA).filter(k => !/\(/.test(k)).join(', ')}, DISABLED (does nothing, explicitly)
  KBD:   letters A-Z, digits 0-9, F1-F24,
         ${kbdNamed.join(', ')}
         shifted symbols: ${shifted.join(' ')}
         combos: MOD+KEY with MOD in ${Object.keys(G7Cfg.MODS).join(', ')} (e.g. "KBD: CTRL+SHIFT+T")
         a modifier alone is a key: "KBD: L-CTRL"
  MSE:   ${Object.keys(G7Cfg.MSE).join(', ')}
  MEDIA: ${Object.keys(G7Cfg.MEDIA).filter(k => G7Cfg.MEDIA[k][0] === K.MEDIA).join(', ')}
  SYS:   PROFILE CYCLE, HAIR TRIG TOGGLE
  MACRO: M1 .. M8 (a macro must have steps first; see MACROS below)
  (SHIFT: not bound directly: use the "shift" edit, which also labels the button.)

GYRO (per profile):
  mode:  ${Object.keys(GMODE).join(', ')}
  act:
${docList(GACT, 'G7_GACT_')}
  btn:   an input id or NONE (the button for HOLD_ENABLE / TOGGLE)
  space:
${docList(GSPACE, 'G7_GSPACE_')}
  invX, invY: true/false
  p1..p6: whole numbers 0-255; workbench slider ranges ${Object.keys(GYRO_RANGE).map(f => `${f} ${GYRO_RANGE[f].join('-')}`).join(', ')}
  Meaning (firmware include/g7_gyro.h):
${gyroDoc.split('\n').map(l => '    ' + l.trim()).join('\n')}

EDITS (a JSON array; profile is always required):
  {"op":"bind","profile":1,"layer":"Shift 2","input":"L4","slot":"tap","action":"KBD: L-CTRL"}
  {"op":"unbind","profile":1,"layer":"Base","input":"A","slot":"hold"}
  {"op":"inherit","profile":1,"layer":"Shift 2","input":"L4"}      clear it: use the Base bindings again
  {"op":"disable","profile":1,"layer":"Base","input":"L5"}         make it do nothing
  {"op":"flags","profile":1,"layer":"Base","input":"A","turbo":true,"latch":false}
  {"op":"shift","profile":1,"set":2,"trigger":"M","mode":"HOLD"}   trigger "NONE" removes the button
  {"op":"gyro","profile":1,"mode":"MOUSE","act":"HOLD_ENABLE","btn":"R4","p1":30}
  {"op":"default_profile","profile":2}
  {"op":"macro","macro":3,"name":"Loot","mode":"HOLD_LOOP","length":0,
   "steps":[{"action":"KBD: E","start":0,"dur":40},{"action":"MSE: WHEEL UP","start":60,"dur":20}]}
     name / mode / length / steps are each optional; given steps replace all of the macro's steps
  {"op":"macro_clear","macro":3}                                    empty M3
  {"op":"bind","profile":1,"layer":"Base","input":"R5","slot":"hold","action":"MACRO: M3"}

MACROS: M1-M8, shared by every profile (no "profile" in a macro edit); bound like any action ("MACRO: M3").
  Steps: up to ${G7Cfg.MACRO_STEPS} per macro, each {"action","start","dur"} in ms from the macro's start (0-65535).
    action: "KBD: ...", "PAD: ...", "MSE: ..." or "MEDIA: ..." as above (not SHIFT, SYS or MACRO), or a mouse move
            "MSE: DX +18" / "MSE: DY -12" (counts, spread evenly over the step's dur; the total is exact)
    A key/button step is held from start to start+dur.  A wheel step is one click at its start.
    Steps may overlap (e.g. hold L-CTRL 0-100 while tapping C at 30).
  The controller steps every ${TICK} ms: a step shorter than that still lasts one ${TICK} ms report.
  Keep key/button steps, and gaps between two presses of the same key, at least ${SHORT_MS} ms.
  name: up to ${G7Cfg.MACRO_NAME} plain characters (shown in the workbench).
  length: ms (0 = right after the last step); a repeating macro starts again after it.
  mode:
${MMODES.map(k => `    ${k}: ${MMODE_WORD[k]}`).join('\n')}
  "While held" / "released" means while its binding is active: a tap binding while the button is
  held (or the ${PULSE_MS} ms pulse when the button also has hold/dbl), a hold binding once held
  past ${HOLD_MS} ms, a toggle binding while toggled on.`);
}

async function cmdShow(opts) {
  const cur = await loadCurrent(opts);
  console.log(`Config from ${cur.source}.`);
  if (opts.save) {
    if (!cur.bytes) throw new UserError('The controller has no stored config to save.');
    fs.writeFileSync(opts.save, Buffer.from(cur.bytes));
    console.log(`Saved the raw config (${cur.bytes.length} bytes) to ${opts.save}.`);
  }
  if (cur.bytes) {
    const fc = firmwareCheck(cur.store, cur.bytes);
    console.log(`Firmware check: ${fc.text}`);
  }
  if (opts.json) { console.log(JSON.stringify(cur.store, null, 1)); return 0; }
  const only = opts.profile !== undefined ? Number(opts.profile) - 1 : undefined;
  console.log(describe(cur.store, only));
  return 0;
}

function readEdits(file) {
  const text = file === '-' ? fs.readFileSync(0, 'utf8') : fs.readFileSync(file, 'utf8');
  try { return JSON.parse(text); } catch (e) { throw new UserError(`The edits are not valid JSON: ${e.message}`); }
}

/* Build, check and save a plan from the current config and a new store. */
function makePlan(cur, next, res, opts, title) {
  const out = [];
  if (res.errors && res.errors.length) {          /* bad edits: say only that */
    console.log(['ERRORS in the edits (nothing was planned):', ...res.errors.map(e => '  - ' + e)].join('\n'));
    return 1;
  }
  /* review and simulate every cell that really changes, plus the ones the edits named */
  res = Object.assign({}, res, { touched: new Set([...(res.touched || []), ...changedCells(cur.store, next)]),
                                 gyroTouched: res.gyroTouched || new Set(),
                                 macrosTouched: new Set([...(res.macrosTouched || []), ...changedMacros(cur.store, next)]) });
  const enc = G7Cfg.encode(next);
  const errors = [];
  enc.warnings.forEach(w => errors.push('encoder: ' + w));
  if (enc.bytes.length > CFG_SIZE) errors.push(`the config would be ${enc.bytes.length} bytes; the controller's area holds ${CFG_SIZE}`);
  const rv = review(next, res);
  errors.push(...rv.errors);
  const changes = diff(cur.store, next);
  out.push(`${title} (current config from ${cur.source})`, '');
  out.push('Changes:');
  out.push(...(changes.length ? changes.map((c, i) => `  ${i + 1}. ${c}`) : ['  (none: the new config is the same as the current one)']));
  const fc = firmwareCheck(next, enc.bytes);
  if (!fc.ok) errors.push(`firmware check: ${fc.text}`);
  out.push('', `Firmware check: ${fc.text}`);
  const sims = [];
  if (fc.ok) {
    for (const key of res.touched || []) {
      const [pi, li, id] = key.split('|').map((v, n) => (n < 2 ? Number(v) : v));
      if (!cellUsed(next.profiles[pi].layers[li][id])) continue;
      if (li === 0 && next.profiles[pi].shifts.some(s => s.trigger === id)) continue;
      sims.push(...simulateCell(next, enc.bytes, pi, li, id));
    }
    if (sims.length) out.push('Simulated on the firmware\'s button engine (src/core/g7_remap.c):', ...sims.map(s => '  ' + s.text));
    /* every macro that changed or that a changed binding starts */
    const mset = new Set(res.macrosTouched);
    for (const key of res.touched || []) {
      const [pi, li, id] = key.split('|').map((v, n) => (n < 2 ? Number(v) : v));
      SLOTS.forEach(a => { const mi = macroOf(next.profiles[pi].layers[li][id][a]); if (mi >= 0) mset.add(mi); });
    }
    for (const mi of [...mset].sort()) {
      if (!next.macros[mi].steps.length) continue;
      const ms = simulateMacro(next, mi);
      out.push(`Macro M${mi + 1} played on the firmware's macro player, one play (${macroCycle(next.macros[mi])} ms):`,
               ...ms.timeline.map(t => '    ' + t), ...ms.checks.map(c => '  ' + c.text));
      sims.push(...ms.checks);
      rv.warnings.push(...ms.warnings);
    }
    sims.filter(s => !s.ok).forEach(s => errors.push('simulation: ' + s.text));
  }
  out.push('', 'Warnings:', ...(rv.warnings.length ? rv.warnings.map(w => '  - ' + w) : ['  (none)']));
  if (errors.length) {
    out.push('', 'ERRORS (nothing was planned):', ...errors.map(e => '  - ' + e));
    console.log(out.join('\n'));
    return 1;
  }
  if (!changes.length) { console.log(out.join('\n')); return 0; }
  const plan = { created: new Date().toISOString(), title, from: cur.source,
                 base: cur.bytes ? hex(cur.bytes) : null, next: hex(enc.bytes), changes, warnings: rv.warnings,
                 offline: !!opts.from };
  fs.mkdirSync(STATE, { recursive: true });
  fs.writeFileSync(PLAN_FILE, JSON.stringify(plan, null, 1));
  out.push('', `New config: ${enc.bytes.length} bytes, CRC ${crcOf(enc.bytes)}.`);
  out.push(opts.from ? 'Planned against a file (--from): apply needs the controller to hold that same config.'
                     : 'Plan saved. Nothing has been sent. To write it: g7-config apply');
  console.log(out.join('\n'));
  return 0;
}

async function cmdPlan(opts, file) {
  if (!file) throw new UserError('usage: g7-config plan EDITS.json   (or - for stdin)');
  const edits = readEdits(file);
  const cur = await loadCurrent(opts);
  const next = clone(cur.store);
  const res = applyEdits(next, edits);
  normalize(next);
  return makePlan(cur, next, res, opts, 'Plan');
}

async function cmdApply(opts) {
  if (!fs.existsSync(PLAN_FILE)) throw new UserError('There is no saved plan. Run `g7-config plan` first.');
  const plan = JSON.parse(fs.readFileSync(PLAN_FILE, 'utf8'));
  const next = unhex(plan.next);
  return withConsole(opts, async con => {
    const { status, bytes } = await con.read();
    const curHex = bytes ? hex(bytes) : null;
    if (curHex !== plan.base) {
      throw new UserError('The controller\'s config changed since the plan was made (or the plan was made against ' +
                          'another config). Nothing was written. Run `g7-config plan` again.');
    }
    fs.mkdirSync(HISTORY, { recursive: true });
    const stamp = new Date().toISOString().replace(/[:.]/g, '-');
    const backup = path.join(HISTORY, `${stamp}-before-${bytes ? status.crc : 'none'}.bin`);
    fs.writeFileSync(backup, bytes ? Buffer.from(bytes) : Buffer.alloc(0));
    if (next.length === 0) await con.clearSaved();
    else await con.writeAndSave(next);
    const after = await con.read();
    const ok = next.length === 0 ? !after.bytes : (after.bytes && sameBytes(after.bytes, next) && after.status.src === 'eeprom');
    fs.appendFileSync(path.join(HISTORY, 'log.txt'),
      `${stamp} ${ok ? 'OK' : 'FAILED'} ${plan.title}: ${bytes ? status.crc : 'none'} -> ${after.bytes ? after.status.crc : 'none'}\n` +
      plan.changes.map(c => `    ${c}\n`).join(''));
    if (!ok) throw new UserError('The controller does not hold the new config after writing. Run `g7-config show` to see what it has.');
    fs.unlinkSync(PLAN_FILE);
    console.log(`Saved on the controller and read back: identical (${next.length} bytes, CRC ${after.bytes ? after.status.crc : '-'}).`);
    console.log(`Previous config kept in ${backup}`);
    console.log(plan.changes.map((c, i) => `  ${i + 1}. ${c}`).join('\n'));
    console.log('If the workbench is open, connect it and load from the controller to see the change.');
    return 0;
  });
}

async function cmdUndo(opts) {
  const files = fs.existsSync(HISTORY) ? fs.readdirSync(HISTORY).filter(f => f.endsWith('.bin')).sort() : [];
  if (!files.length) throw new UserError('There is no backup to go back to.');
  const file = path.join(HISTORY, files[files.length - 1]);
  const prev = new Uint8Array(fs.readFileSync(file));
  const cur = await loadCurrent(opts);
  const next = prev.length ? storeFromBlob(prev) : identityStore();
  const res = { errors: [], touched: new Set(), gyroTouched: new Set(), shiftTouched: new Set() };
  if (!prev.length) {
    console.log('The backup is "no stored config": undo clears the controller\'s config (it goes back to its built-in defaults).');
  }
  const rc = makePlan(cur, next, res, opts, `Undo: back to ${path.basename(file)}`);
  if (rc === 0 && !prev.length && fs.existsSync(PLAN_FILE)) {   /* write "nothing" = cfg clear */
    const plan = JSON.parse(fs.readFileSync(PLAN_FILE, 'utf8'));
    plan.next = '';
    fs.writeFileSync(PLAN_FILE, JSON.stringify(plan, null, 1));
  }
  return rc;
}

/* `cfg: o <t> b=.. m=.. k=a,b,c,d mb=.. c=x,y x= y= w= l=` (g7_cfg_target.c watch_log) -> trace row */
function parseOLine(line) {
  const m = /cfg: o (\d+) b=([0-9a-f]+) m=([0-9a-f]+) k=([0-9a-f]+),([0-9a-f]+),([0-9a-f]+),([0-9a-f]+) mb=([0-9a-f]+) c=([0-9a-f]+),([0-9a-f]+) x=(-?\d+) y=(-?\d+) w=(-?\d+) l=(\d+)/.exec(line);
  if (!m) return null;
  const h = i => parseInt(m[i], 16), toks = new Set();
  for (let b = 0; b < 32; b++) if (h(2) & (2 ** b)) toks.add(`pad:${b}`);
  for (let b = 0; b < 8; b++) if (h(3) & (1 << b)) toks.add(`modbit:${b}`);
  for (let k = 4; k <= 7; k++) if (h(k)) toks.add(`key:${h(k)}`);
  for (let b = 0; b < 8; b++) if (h(8) & (1 << b)) toks.add(`mbtn:${b + 1}`);
  for (let k = 9; k <= 10; k++) if (h(k)) toks.add(`media:${h(k)}`);
  if (Number(m[14])) toks.add(`layer:${m[14]}`);
  return { t: Number(m[1]), toks, mx: Number(m[11]), my: Number(m[12]), wheel: Number(m[13]) };
}
const TRY_IGNORE = /^(lx|ly|rx|ry|greq|unsup)|^(lt|rt)$/;     /* not in the controller's log line */
async function cmdTry(opts) {
  const id = String(opts.input || '').toUpperCase();
  if (!(id in BTN)) throw new UserError(`usage: g7-config try --input ID [--ms N] [--watch N] [--profile N]; ID one of ${INPUTS.join(', ')}`);
  const ms = Number(opts.ms || 400), watch = Number(opts.watch || ms + 600);
  if (!Number.isInteger(ms) || ms < 10 || ms > 10000) throw new UserError('--ms: 10-10000');
  if (!Number.isInteger(watch) || watch < ms || watch > 15000) throw new UserError('--watch: from --ms to 15000');
  return withConsole(opts, async con => {
    const { status, bytes } = await con.read();
    if (!bytes) throw new UserError('The controller has no stored config, so its config engine is off: nothing to try.');
    const st = storeFromBlob(bytes);
    const want = opts.profile !== undefined ? Number(opts.profile) : status.prof;
    if (!Number.isInteger(want) || want < 1 || want > status.nprof) throw new UserError(`--profile: 1-${status.nprof}`);
    const restore = want !== status.prof ? status.prof : 0;
    let rows;
    try {
      if (restore) await con.ask(`cfg profile ${want}`, new RegExp(`cfg: profile ${want}/`));
      con.tap = [];
      await con.ask(`cfg press ${BTN[id]} ${ms} ${watch}`, /cfg: t start press/);
      await con.wait(/cfg: t end/, watch + 4000);
      rows = con.tap.map(parseOLine).filter(Boolean);
    } finally {
      con.tap = null;
      if (restore) await con.ask(`cfg profile ${restore}`, new RegExp(`cfg: profile ${restore}/`));
    }
    const hw = traceEvents(rows);
    const simTr = parseTrace(sim([`blob ${hex(bytes)}`, `profile ${want - 1}`, `press ${BTN[id]}`, `trace ${ms}`,
                                  `release ${BTN[id]}`, `trace ${watch - ms + TICK}`]))
      .map(r => ({ ...r, toks: new Set([...r.toks].filter(t => !TRY_IGNORE.test(t))) }));
    const sm = traceEvents(simTr);
    const out = [`On the controller: profile ${want}${restore ? ` (switched back to ${restore} afterwards)` : ''}, ` +
                 `${id} held ${ms} ms, recorded ${watch} ms. Nothing was sent to the computer or console it is connected to.`];
    out.push(...(hw.lines.length ? hw.lines.map(l => '  ' + l) : ['  (it sent nothing)']));
    /* compare with the simulation: same presses, times within two ticks, exact mouse totals */
    const tol = 2 * TICK, diffs = [];
    const keys = new Set([...Object.keys(hw.iv), ...Object.keys(sm.iv)]);
    for (const k of keys) {
      const a = hw.iv[k] || [], b = sm.iv[k] || [];
      if (a.length !== b.length) { diffs.push(`${tokenWords(k)}: pressed ${a.length}x on the controller, ${b.length}x in the simulation`); continue; }
      a.forEach((x, n) => {
        const y = b[n];
        const off = (p, q) => (p === null || q === null ? p !== q : Math.abs(p - q) > tol);
        if (off(x[0], y[0]) || off(x[1], y[1])) {
          diffs.push(`${tokenWords(k)} press ${n + 1}: ${x[0]}-${x[1] === null ? 'end' : x[1]} ms on the controller, ` +
                     `${y[0]}-${y[1] === null ? 'end' : y[1]} ms in the simulation`);
        }
      });
    }
    if (hw.mx !== sm.mx || hw.my !== sm.my) diffs.push(`mouse moved ${moveWord(hw.mx, hw.my) || 'nothing'} on the controller, ${moveWord(sm.mx, sm.my) || 'nothing'} in the simulation`);
    if (hw.wheel !== sm.wheel) diffs.push(`mouse wheel ${hw.wheel} on the controller, ${sm.wheel} in the simulation`);
    if (diffs.length) {
      out.push('', 'DIFFERENT from the simulation (the controller is the truth):', ...diffs.map(d => '  - ' + d),
               'A button touched during the test, or a layer or toggle already on, also shows up here.');
    } else {
      out.push('', `MATCH: the controller did what the simulation says (same presses, times within ${tol} ms, same mouse totals).`);
    }
    console.log(out.join('\n'));
    return diffs.length ? 1 : 0;
  });
}

function cmdHistory() {
  const log = path.join(HISTORY, 'log.txt');
  console.log(fs.existsSync(log) ? fs.readFileSync(log, 'utf8') : '(no changes written yet)');
  console.log(`Backups: ${HISTORY}`);
  return 0;
}

function parseArgs(argv) {
  const opts = {}, rest = [];
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (['--port', '--from', '--profile', '--save', '--input', '--ms', '--watch'].includes(a)) opts[a.slice(2)] = argv[++i];
    else if (a === '--json') opts.json = true;
    else rest.push(a);
  }
  return { opts, rest };
}

async function main(argv) {
  const { opts, rest } = parseArgs(argv);
  switch (rest[0]) {
    case 'vocab': cmdVocab(); return 0;
    case 'show': return cmdShow(opts);
    case 'plan': return cmdPlan(opts, rest[1]);
    case 'apply': return cmdApply(opts);
    case 'undo': return cmdUndo(opts);
    case 'history': return cmdHistory();
    case 'try': return cmdTry(opts);
    default:
      console.log('usage: g7-config vocab | show [--profile N] [--json] [--from FILE] [--save FILE] | plan EDITS.json|- [--from FILE] | apply | undo | history | try --input ID [--ms N] [--watch N] [--profile N]   [--port PATH]');
      return 2;
  }
}

module.exports = { simulateMacro, macroCycle, describeMacro, changedMacros, parseOLine, traceEvents,
                   storeFromBlob, identityStore, applyEdits, normalize, review, diff, describe, firmwareCheck,
                   simulateCell, expectedDump, expectTokens, sim, canon, LAYERS, SLOTS };
if (require.main === module) {
  main(process.argv.slice(2)).then(rc => process.exit(rc), e => {
    if (e instanceof UserError) { console.error(e.message); process.exit(1); }
    console.error(e.stack || String(e)); process.exit(3);
  });
}
