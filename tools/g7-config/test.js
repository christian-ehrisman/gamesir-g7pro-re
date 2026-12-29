#!/usr/bin/env node
/* Offline tests for tools/g7-config (make -C impl/g7pro-fw cfgtool-test; also run by
 * `make test` when node is installed).  No controller needed.  Every action name the
 * tool offers is bound, encoded with the workbench encoder, checked by the firmware's
 * own parser and played on the firmware's button engine (build/cfgsim). */
'use strict';
const path = require('path');
const T = require('./g7-config.js');
const G7Cfg = require('../g7-workbench/g7cfg.js');
const { BTN, K } = G7Cfg;

let checks = 0, fails = 0;
function check(cond, msg) { checks++; if (!cond) { fails++; console.log('FAIL', msg); } }
const hex = b => Buffer.from(b).toString('hex');

function build(edits) {
  const st = T.identityStore();
  const res = T.applyEdits(st, edits);
  T.normalize(st);
  return { st, res, bytes: G7Cfg.encode(st).bytes };
}
/* Tap A (Base) on a config where A is bound to `action`; returns the output tokens. */
function tapTokens(actions) {
  const script = [];
  for (const a of actions) {
    const { bytes } = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: a }]);
    script.push(`blob ${hex(bytes)}`, 'profile 0', 'run 20', 'report', `press ${BTN.A}`, 'run 30', `release ${BTN.A}`, 'run 250', 'report');
  }
  const outs = T.sim(script).filter(l => l.startsWith('out'));
  return actions.map((a, i) => outs[2 * i + 1].split(' ').slice(1));
}

/* 1. The built-in defaults: firmware accepts them, round trip is exact. */
{
  const { st, bytes } = build([]);
  check(T.firmwareCheck(st, bytes).ok, 'identity config passes the firmware check');
  check(hex(G7Cfg.encode(T.storeFromBlob(bytes)).bytes) === hex(bytes), 'identity round trip');
}

/* 2. Every action name in the vocabulary does what the tool expects on the firmware. */
{
  const names = [];
  Object.keys(BTN).forEach(k => names.push('PAD: ' + k));
  Object.keys(G7Cfg.PAD_EXTRA).forEach(k => names.push('PAD: ' + k));
  'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'.split('').forEach(c => names.push('KBD: ' + c));
  for (let f = 1; f <= 24; f++) names.push('KBD: F' + f);
  Object.keys(G7Cfg.KBD_NAMED).forEach(k => names.push('KBD: ' + k));
  ['CTRL+SHIFT+T', 'CMD+SPACE', 'SHIFT++', 'ALT+F4', 'R-GUI+L'].forEach(c => names.push('KBD: ' + c));
  Object.keys(G7Cfg.MSE).forEach(k => names.push('MSE: ' + k));
  Object.keys(G7Cfg.MEDIA).forEach(k => names.push('MEDIA: ' + k));
  names.push('SYS: PROFILE CYCLE', 'SYS: HAIR TRIG TOGGLE');
  const got = tapTokens(names);
  names.forEach((n, i) => {
    const kc = G7Cfg.parseAction(n);
    const want = T.expectTokens(kc);
    check(want.length > 0, `${n}: has an expected output`);
    check(want.every(t => got[i].includes(t)), `${n}: firmware output [${got[i]}] includes [${want}]`);
    const { st, bytes } = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: n }]);
    if (i % 7 === 0) check(T.firmwareCheck(st, bytes).ok, `${n}: firmware check`);
  });
  /* Golden values from the USB HID usage tables, independent of the tool's code. */
  const gold = { 'KBD: A': ['key:4'], 'KBD: L-CTRL': ['modbit:0'], 'KBD: !': ['key:30', 'modbit:1'],
                 'KBD: CTRL+SHIFT+T': ['key:23', 'modbit:0', 'modbit:1'], 'KBD: F13': ['key:104'],
                 'KBD: ENTER': ['key:40'], 'MSE: LEFT CLICK': ['mbtn:1'], 'MSE: RIGHT CLICK': ['mbtn:2'],
                 'MEDIA: VOL UP': ['media:233'], 'MEDIA: PLAY/PAUSE': ['media:205'], 'PAD: B': [`pad:${BTN.B}`],
                 'PAD: LS UP': ['ly:+'], 'MSE: WHEEL DOWN': ['wheel:down'], 'SYS: PROFILE CYCLE': ['event:1'] };
  const gn = Object.keys(gold), gg = tapTokens(gn);
  gn.forEach((n, i) => check(JSON.stringify(gg[i].filter(t => !t.startsWith('pad:') || n.startsWith('PAD')).sort()) ===
                             JSON.stringify(gold[n].slice().sort()), `${n}: firmware sends exactly [${gold[n]}], got [${gg[i]}]`));
  check(JSON.stringify(tapTokens(['PAD: DISABLED'])[0]) === '[]', 'PAD: DISABLED sends nothing');
}

/* 3. Layers, slots and the review rules. */
{
  const { st, res, bytes } = build([
    { op: 'shift', profile: 1, set: 2, trigger: 'M', mode: 'HOLD' },
    { op: 'bind', profile: 1, layer: 'Shift 2', input: 'L4', slot: 'tap', action: 'KBD: L-CTRL' },
    { op: 'shift', profile: 1, set: 4, trigger: 'L5', mode: 'TOGGLE' },
    { op: 'bind', profile: 1, layer: 'Shift 4', input: 'B', slot: 'tap', action: 'MSE: LEFT CLICK' },
    { op: 'bind', profile: 1, layer: 'Base', input: 'X', slot: 'hold', action: 'KBD: R' },
    { op: 'bind', profile: 1, layer: 'Base', input: 'Y', slot: 'dbl', action: 'KBD: SPACE' },
    { op: 'bind', profile: 1, layer: 'Base', input: 'LB', slot: 'toggle', action: 'MSE: RIGHT CLICK' },
    { op: 'flags', profile: 1, layer: 'Base', input: 'RB', turbo: true, latch: true }
  ]);
  check(res.errors.length === 0, `no edit errors: ${res.errors}`);
  check(st.profiles[0].layers[0].M.tap === 'SHIFT: SET 2 (HOLD)', 'shift op labels the button like the workbench');
  check(T.firmwareCheck(st, bytes).ok, 'layered config passes the firmware check');
  const sims = [['Shift 2', 'L4', 'keyboard L-CTRL', 'hold M'], ['Shift 4', 'B', 'mouse LEFT CLICK', 'press L5 once'],
                ['Base', 'X', 'keyboard R', 'hold X'], ['Base', 'Y', 'keyboard SPACE', 'double-tap Y'],
                ['Base', 'LB', 'mouse RIGHT CLICK', 'press LB once']];
  for (const [layer, id, words, how] of sims) {
    const r = T.simulateCell(st, bytes, 0, T.LAYERS.indexOf(layer), id);
    const hit = r.find(x => x.text.includes(words) && x.text.includes(how));
    check(r.every(x => x.ok) && hit && hit.text.includes(how), `${layer} ${id}: simulated "${how}" -> "${words}": ${r.map(x => x.text)}`);
  }
  const rv = T.review(st, res);
  check(rv.errors.length === 0, `no review errors: ${rv.errors}`);
  check(rv.warnings.some(w => /Base · X: because it also has a hold/.test(w)), 'hold delays the tap: warned');
  check(rv.warnings.some(w => /every press of LB also switches its toggle/.test(w)), 'toggle fires on every press: warned');
  const d = T.diff(T.identityStore(), st).join('\n');
  check(/Shift 2 button: no button -> hold M/.test(d), 'diff names the new shift button');
  check(/Shift 2 · L4 \(L4 back paddle\): uses Base \(tap: gamepad L4\) -> tap: keyboard L-CTRL/.test(d), `diff explains the override: ${d}`);

  /* the same input in a Shift layer: Base slots that stop happening are named */
  const b2 = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'hold', action: 'KBD: Q' },
                    { op: 'shift', profile: 1, set: 1, trigger: 'R4', mode: 'HOLD' },
                    { op: 'bind', profile: 1, layer: 'Shift 1', input: 'A', slot: 'tap', action: 'KBD: E' }]);
  const w2 = T.review(b2.st, b2.res).warnings.join('\n');
  check(/Base hold \(keyboard Q\) will not happen/.test(w2), `lost Base slot warned: ${w2}`);

  /* combos that close the focused window are warned (CTRL+ALT+F4 closed WoW, 2026-12-28) */
  const bk = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'X', slot: 'tap', action: 'KBD: CTRL+ALT+F4' },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'Y', slot: 'tap', action: 'KBD: CTRL+ALT+F9' }]);
  const wk = T.review(bk.st, bk.res).warnings;
  check(wk.some(w => /X · tap: .*Alt\+F4 closes the window/.test(w)), `Ctrl+Alt+F4 warned (${wk})`);
  check(!wk.some(w => / Y · /.test(w)), 'Ctrl+Alt+F9 not warned');

  /* binding a shift button is an error (the firmware ignores it) */
  const b3 = build([{ op: 'shift', profile: 1, set: 1, trigger: 'R4', mode: 'HOLD' },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'R4', slot: 'hold', action: 'KBD: Q' }]);
  check(T.review(b3.st, b3.res).errors.some(e => /is_shift_key/.test(e)), 'binding a shift button: error');

  /* ... but in another Shift layer it is allowed: pressed while that layer is on, it is that binding */
  const b3c = build([{ op: 'shift', profile: 1, set: 1, trigger: 'R4', mode: 'HOLD' },
                     { op: 'shift', profile: 1, set: 2, trigger: 'L4', mode: 'HOLD' },
                     { op: 'bind', profile: 1, layer: 'Shift 1', input: 'L4', slot: 'tap', action: 'MSE: LEFT CLICK' }]);
  const r3c = T.review(b3c.st, b3c.res);
  check(r3c.errors.length === 0, `shift button bound in another layer: no error (${r3c.errors})`);
  check(r3c.warnings.some(w => /also the Shift 2 button\. Pressed while Shift 1 is already on/.test(w)),
        'shift button bound in another layer: explained');
  const s3c = T.simulateCell(b3c.st, b3c.bytes, 0, 1, 'L4');
  check(s3c.length && s3c.every(x => x.text.startsWith('OK')) && /hold R4, then tap L4 -> mouse LEFT CLICK/.test(s3c[0].text),
        `shift button bound in another layer: simulated on the engine (${s3c.map(x => x.text)})`);
  /* bound (tap) in its own layer: held with the button, simulated as "hold L4" */
  const b3d = build([{ op: 'shift', profile: 1, set: 2, trigger: 'L4', mode: 'HOLD' },
                     { op: 'bind', profile: 1, layer: 'Shift 2', input: 'L4', slot: 'tap', action: 'KBD: L-CTRL+L-ALT' }]);
  const r3d = T.review(b3d.st, b3d.res);
  check(r3d.errors.length === 0 && r3d.warnings.some(w => /holding L4 now sends .* for as long as it is held/.test(w)),
        `own-layer binding allowed and explained (${r3d.errors} | ${r3d.warnings})`);
  const s3d = T.simulateCell(b3d.st, b3d.bytes, 0, 2, 'L4');
  check(s3d.length === 1 && s3d[0].ok && /hold L4 \(300 ms\) -> .*L-CTRL.*L-ALT.*Shift 2/.test(s3d[0].text),
        `own-layer binding simulated (${s3d.map(x => x.text)})`);
  const b3e = build([{ op: 'shift', profile: 1, set: 2, trigger: 'L4', mode: 'HOLD' },
                     { op: 'bind', profile: 1, layer: 'Shift 2', input: 'L4', slot: 'hold', action: 'KBD: Q' }]);
  check(T.review(b3e.st, b3e.res).errors.some(e => /only has a tap binding/.test(e)), 'own-layer non-tap slot: error');

  /* making a button with other bindings a shift button: they are named as ignored */
  const b3b = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'M', slot: 'hold', action: 'KBD: Q' },
                     { op: 'shift', profile: 1, set: 2, trigger: 'M', mode: 'HOLD' }]);
  check(T.review(b3b.st, b3b.res).warnings.some(w => /M is now the Shift 2 button.*Base hold \(keyboard Q\)/.test(w)),
        'new shift button with other bindings: warned');

  /* a layer nothing turns on: warning, and no simulation claim */
  const b4 = build([{ op: 'bind', profile: 1, layer: 'Shift 3', input: 'A', slot: 'tap', action: 'KBD: Z' }]);
  check(T.review(b4.st, b4.res).warnings.some(w => /nothing turns Shift 3 on/.test(w)), 'unreachable layer warned');
  check(T.simulateCell(b4.st, b4.bytes, 0, 3, 'A')[0].text.startsWith('SKIP'), 'unreachable layer not simulated');

  /* trigger loses analog */
  const b5 = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'LT', slot: 'tap', action: 'MSE: RIGHT CLICK' }]);
  check(T.review(b5.st, b5.res).warnings.some(w => /analog/.test(w)), 'LT remap warns about analog');

  /* inherit / disable */
  const b6 = build([{ op: 'shift', profile: 1, set: 1, trigger: 'R4', mode: 'HOLD' },
                    { op: 'bind', profile: 1, layer: 'Shift 1', input: 'A', slot: 'tap', action: 'KBD: E' },
                    { op: 'inherit', profile: 1, layer: 'Shift 1', input: 'A' },
                    { op: 'disable', profile: 1, layer: 'Base', input: 'L5' }]);
  check(b6.st.profiles[0].layers[1].A.tap === 'NONE', 'inherit clears the Shift cell');
  check(T.simulateCell(b6.st, b6.bytes, 0, 0, 'L5')[0].text.includes('-> nothing'), 'disabled input sends nothing');
  check(T.simulateCell(b6.st, b6.bytes, 0, 1, 'A').length === 0, 'inherited cell has nothing of its own to simulate');

  /* moving a shift button gives the old one back its own button */
  const b7 = build([{ op: 'shift', profile: 1, set: 1, trigger: 'R4', mode: 'HOLD' },
                    { op: 'shift', profile: 1, set: 1, trigger: 'M' }]);
  check(b7.st.profiles[0].layers[0].R4.tap === 'PAD: R4' && b7.st.profiles[0].layers[0].M.tap === 'SHIFT: SET 1 (HOLD)',
        'moved shift button: old one restored, new one labelled');
}

/* 4. Edit validation. */
{
  const bad = [
    [{ op: 'bind', profile: 1, layer: 'Layer 2', input: 'A', slot: 'tap', action: 'KBD: A' }, /layer/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'Z9', slot: 'tap', action: 'KBD: A' }, /input/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'press', action: 'KBD: A' }, /slot/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: 'KBD: control' }, /L-CTRL/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: 'MACRO: M9' }, /MACRO: M1/],
    [{ op: 'macro', macro: 9, steps: [] }, /1-8/],
    [{ op: 'macro', macro: 1, profile: 1, steps: [] }, /does not take profile/],
    [{ op: 'macro', macro: 1, mode: 'FOREVER' }, /HOLD_LOOP/],
    [{ op: 'macro', macro: 1, name: 'a name that is far too long' }, /16/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'E', start: 0, dur: 40 }] }, /"KBD: E"/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'SHIFT: SET 1 (HOLD)', start: 0, dur: 40 }] }, /cannot be a macro step/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'MACRO: M2', start: 0, dur: 40 }] }, /cannot be a macro step/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'KBD: E', start: -5, dur: 40 }] }, /0-65535/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'KBD: E', start: 0, dur: 40, repeat: 2 }] }, /does not take repeat/],
    [{ op: 'macro', macro: 1, steps: Array.from({ length: 65 }, (_, k) => ({ action: 'KBD: E', start: k * 50, dur: 20 })) }, /at most 64/],
    [{ op: 'macro', macro: 1, steps: [{ action: 'MSE: DY +40000', start: 0, dur: 40 }] }, /out of range/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: 'SHIFT: SET 1 (HOLD)' }, /shift/],
    [{ op: 'bind', profile: 2, layer: 'Base', input: 'A', slot: 'tap', action: 'KBD: A' }, /profile 2/],
    [{ op: 'bind', layer: 'Base', input: 'A', slot: 'tap', action: 'KBD: A' }, /needs profile/],
    [{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: 'KBD: A', extra: 1 }, /does not take/],
    [{ op: 'shift', profile: 1, set: 5, trigger: 'M' }, /set/],
    [{ op: 'gyro', profile: 1, mode: 'TRACKBALL' }, /gyro mode/],
    [{ op: 'gyro', profile: 1, p1: 300 }, /0-255/],
    [{ op: 'frobnicate', profile: 1 }, /unknown op/]
  ];
  for (const [e, re] of bad) {
    const st = T.identityStore();
    const r = T.applyEdits(st, [e]);
    check(r.errors.length === 1 && re.test(r.errors[0]), `rejects ${JSON.stringify(e)}: ${r.errors}`);
  }
  const g = build([{ op: 'gyro', profile: 1, mode: 'MOUSE', act: 'HOLD_ENABLE', btn: 'R4', p1: 90, invY: true }]);
  check(T.firmwareCheck(g.st, g.bytes).ok, 'gyro config passes the firmware check');
  check(T.review(g.st, g.res).warnings.some(w => /p1=90 is outside/.test(w)), 'gyro value outside the slider range warned');
}

/* 5. The firmware check is not vacuous. */
{
  const { st, bytes } = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'A', slot: 'tap', action: 'KBD: A' }]);
  const other = T.identityStore();                    /* the tool means identity, the bytes say KBD A */
  check(!T.firmwareCheck(other, bytes).ok && /MISMATCH/.test(T.firmwareCheck(other, bytes).text), 'mismatch detected');
  const broken = Uint8Array.from(bytes);
  const at = broken.length - 12 - 3;                  /* last entry's kind byte, before the gyro block */
  broken[at] = 0x7F;
  const crc = G7Cfg.crc16(broken, 8, broken.length);
  broken[6] = crc & 0xFF; broken[7] = crc >> 8;
  const fc = T.firmwareCheck(st, broken);
  check(!fc.ok && /rc=-5/.test(fc.text), `invalid kind rejected by the firmware parser: ${fc.text}`);
  check(K.KBD === 2, 'kind numbering matches g7_remap.h (G7_RK_KBD = 2)');
}

/* 6. Macros (blob v3): firmware parser, exact round trip, the firmware's macro player. */
{
  const ALL = [{ action: 'KBD: L-CTRL', start: 0, dur: 100 }, { action: 'KBD: C', start: 30, dur: 30 },
               { action: 'PAD: X', start: 0, dur: 40 }, { action: 'PAD: LS UP', start: 50, dur: 30 },
               { action: 'MSE: LEFT CLICK', start: 60, dur: 20 }, { action: 'MSE: WHEEL DOWN', start: 90, dur: 20 },
               { action: 'MEDIA: VOL UP', start: 100, dur: 30 }, { action: 'MSE: DX -7', start: 10, dur: 5 },
               { action: 'MSE: DY +18', start: 52, dur: 56 }, { action: 'KBD: SHIFT+1', start: 120, dur: 20 }];
  for (const mode of T.MMODES || ['ONCE', 'HOLD_LOOP', 'TOGGLE_LOOP', 'COMPLETE']) {
    const b = build([{ op: 'macro', macro: 2, name: 'All ' + mode, mode, steps: ALL },
                     { op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'tap', action: 'MACRO: M2' }]);
    check(b.res.errors.length === 0, `${mode}: no edit errors ${b.res.errors}`);
    check(b.bytes[2] === 3, `${mode}: a defined macro makes a v3 blob`);
    const fc = T.firmwareCheck(b.st, b.bytes);
    check(fc.ok && /1 macro/.test(fc.text), `${mode}: firmware check ${fc.text}`);
    check(hex(G7Cfg.encode(T.storeFromBlob(b.bytes)).bytes) === hex(b.bytes), `${mode}: v3 round trip exact`);
    const ms = T.simulateMacro(b.st, 1);
    check(ms.checks.every(c => c.ok), `${mode}: macro player checks: ${ms.checks.filter(c => !c.ok).map(c => c.text)}`);
    check(ms.checks.length >= 5, `${mode}: steps, mouse, wheel, end and mode checked (${ms.checks.length})`);
    check(ms.warnings.length === 0, `${mode}: no false warnings: ${ms.warnings}`);
    const tl = ms.timeline.join('\n');
    check(/0 ms: keyboard L-CTRL down/.test(tl) && /30 ms: keyboard C down/.test(tl) && /mouse moves left 7 and down 18 in total/.test(tl),
          `${mode}: timeline from the firmware: ${tl}`);
    const cell = T.simulateCell(b.st, b.bytes, 0, 0, 'R5');
    check(cell.length === 1 && cell[0].ok && /starts M2/.test(cell[0].text), `${mode}: binding starts the macro: ${cell.map(c => c.text)}`);
  }
  /* empty macros keep the v2 blob, so existing configs are byte-identical */
  check(build([]).bytes[2] === 2, 'no macros: still a v2 blob');
  /* merged presses and short steps are warned; the firmware trace decides */
  const m1 = build([{ op: 'macro', macro: 1, mode: 'COMPLETE', steps: [{ action: 'KBD: E', start: 0, dur: 20 }, { action: 'KBD: E', start: 20, dur: 20 },
                                                                       { action: 'KBD: Q', start: 60, dur: 5 }] },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'tap', action: 'MACRO: M1' }]);
  const s1 = T.simulateMacro(m1.st, 0);
  check(s1.checks.every(c => c.ok), `merged/short macro still plays: ${s1.checks.map(c => c.text)}`);
  check(s1.warnings.some(w => /step 2 .*runs into/.test(w)), `presses with no gap warned: ${s1.warnings}`);
  check(T.review(m1.st, m1.res).warnings.some(w => /step 3 .*shorter than 20 ms/.test(w)), 'short step warned');
  /* binding an empty macro is an error */
  const m2 = build([{ op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'tap', action: 'MACRO: M4' }]);
  check(T.review(m2.st, m2.res).errors.some(e => /M4 has no steps/.test(e)), 'empty macro binding: error');
  /* ONCE on a tap that is only a 40 ms pulse; TOGGLE_LOOP on a toggle slot; unbound; never released */
  const m3 = build([{ op: 'macro', macro: 1, mode: 'ONCE', steps: [{ action: 'KBD: E', start: 0, dur: 100 }] },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'tap', action: 'MACRO: M1' },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'hold', action: 'KBD: F13' },
                    { op: 'macro', macro: 2, mode: 'TOGGLE_LOOP', steps: [{ action: 'KBD: R', start: 0, dur: 40 }], length: 100 },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'L5', slot: 'toggle', action: 'MACRO: M2' },
                    { op: 'macro', macro: 3, mode: 'HOLD_LOOP', steps: [{ action: 'KBD: W', start: 0, dur: 100 }] }]);
  const w3 = T.review(m3.st, m3.res).warnings.join('\n');
  check(/only its first 40 ms will play/.test(w3), `ONCE on a pulse tap warned: ${w3}`);
  check(/three presses to stop/.test(w3), 'TOGGLE_LOOP on a toggle slot warned');
  check(/M3 is not bound/.test(w3), 'unbound macro warned');
  check(/never released between repeats/.test(w3), 'loop that never releases warned');
  /* the binding sim catches a macro that cannot start: ONCE, first step after the 30 ms tap */
  const m4 = build([{ op: 'macro', macro: 1, mode: 'ONCE', steps: [{ action: 'KBD: E', start: 100, dur: 40 }] },
                    { op: 'bind', profile: 1, layer: 'Base', input: 'R5', slot: 'tap', action: 'MACRO: M1' }]);
  const c4 = T.simulateCell(m4.st, m4.bytes, 0, 0, 'R5');
  check(!c4[0].ok && /use mode COMPLETE/.test(c4[0].text), `late ONCE macro on a short tap: FAIL ${c4[0].text}`);
  /* clearing a bound macro warns; diff names it */
  const m5st = T.storeFromBlob(m3.bytes);
  const r5 = T.applyEdits(m5st, [{ op: 'macro_clear', macro: 1 }]);
  T.normalize(m5st);
  check(T.review(m5st, r5).warnings.some(w => /M1 is now empty but still bound/.test(w)), 'clearing a bound macro warned');
  check(/Macro: M1: plays once/.test(T.diff(T.storeFromBlob(m3.bytes), m5st).join('\n')), 'diff names the macro change');
  /* the firmware check is not vacuous for macros */
  const bad = Uint8Array.from(m4.bytes);
  bad[bad.length - 8] = 0x7F;                         /* the last step's kind */
  const crc = G7Cfg.crc16(bad, 8, bad.length);
  bad[6] = crc & 0xFF; bad[7] = crc >> 8;
  const fc = T.firmwareCheck(m4.st, bad);
  check(!fc.ok && /rc=-7/.test(fc.text), `bad macro step rejected by the firmware parser: ${fc.text}`);
  const other = T.storeFromBlob(m4.bytes);
  other.macros[0].steps[0].start = 90;
  check(/MISMATCH/.test(T.firmwareCheck(other, m4.bytes).text), 'macro step mismatch detected');
}

/* 7. `try`: the controller's watch line (g7_cfg_target.c watch_log) parses into the simulator's tokens. */
{
  const r = T.parseOLine('  1.234   5.678 cfg: o 189 b=100 m=3 k=8,2c,0,0 mb=1 c=e9,0 x=-2 y=18 w=1 l=2');
  check(r && r.t === 189 && r.mx === -2 && r.my === 18 && r.wheel === 1, `watch line numbers: ${JSON.stringify(r)}`);
  const want = ['pad:8', 'modbit:0', 'modbit:1', 'key:8', 'key:44', 'mbtn:1', 'media:233', 'layer:2'];
  check(r && want.every(t => r.toks.has(t)) && r.toks.size === want.length, `watch line tokens: ${r && [...r.toks]}`);
  const ev = T.traceEvents([{ t: 0, toks: new Set(['key:8']), mx: 0, my: 0, wheel: 0 },
                            { t: 40, toks: new Set(), mx: 0, my: 3, wheel: 0 }]);
  check(ev.iv['key:8'][0][0] === 0 && ev.iv['key:8'][0][1] === 40 && ev.my === 3, 'press intervals from a trace');
}

console.log(`g7-config tests: ${checks} checks, ${fails} failed`);
process.exit(fails ? 1 : 0);
