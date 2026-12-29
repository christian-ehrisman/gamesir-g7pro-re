#!/usr/bin/env node
/* Tests for g7ota.js, the web flasher's update code.
 *
 *   node tools/g7-workbench/test-ota.js            offline: checksums, image
 *                                                  checks, full update against
 *                                                  a mock of the firmware
 *   node tools/g7-workbench/test-ota.js --live     + `ota status` on the
 *                                                  controller (/dev/cu.usbmodemG7PRO*)
 *   ... --live --send [slot.bin]                   + write and verify the spare
 *                                                  slot (no commit: nothing is
 *                                                  installed, `ota abort` after)
 */
'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');
const { spawnSync } = require('child_process');
const O = require('./g7ota.js');

const ROOT = path.resolve(__dirname, '..', '..');
const STOCK = path.join(ROOT, 'binaries/g7pro-official/backups/controller-v255-full-flash.bin');
const BUILD = path.join(ROOT, 'impl/g7pro-fw/build/g7pro-slot.bin');
const enc = new TextEncoder();
let failed = 0;

async function test(name, fn) {
  try {
    await fn();
    console.log(`ok   ${name}`);
  } catch (e) {
    failed++;
    console.log(`FAIL ${name}\n     ${e && e.stack ? e.stack.split('\n').slice(0, 3).join('\n     ') : e}`);
  }
}

/* A synthetic slot image: random stream, valid header (as g7image.py). */
function makeImage(streamLen, version = 0, seed = 1) {
  let x = seed;
  const stream = new Uint8Array(streamLen);
  for (let i = 0; i < streamLen; i++) { x = (x * 1103515245 + 12345) >>> 0; stream[i] = x >>> 24; }
  const d = new Uint8Array(32).fill(0xFF);
  const put16 = (o, v) => { d[o] = v & 0xFF; d[o + 1] = v >> 8; };
  put16(2, 0x1234);                                // dcrc: not checked by the host
  put16(4, O.crc16(stream));
  put16(6, version);
  d[8] = streamLen & 0xFF; d[9] = (streamLen >> 8) & 0xFF; d[10] = (streamLen >> 16) & 0xFF; d[11] = 0;
  put16(0, O.crc16(d.subarray(2)));
  const img = new Uint8Array(32 + streamLen);
  img.set(O.jlEnc(d, 0xFFFF), 0);
  img.set(stream, 32);
  return img;
}

/* Mock of the firmware's `ota` console (g7_ota_target.c): same replies,
 * device timestamps, and the USB receive rules the real one has.  Every
 * write must be one line below 64 bytes ending in "\n" (no "\r"), and the
 * next line may only be sent after the reply to the previous one. */
function mockController(opts = {}) {
  const m = {
    running: 0x86000, runVersion: 0, flashId: opts.flashId || 'cd7114', otaSupported: opts.otaSupported !== false,
    state: 0, target: 0, total: 0, crc: 0, img: null, need: 0, have: 0, off: 0, wcrc: 0, buf: null,
    written: null, lineCount: 0, inFlight: false, violations: [],
    dropLines: new Set(opts.dropLines || []),     // line numbers to lose (a jammed packet)
    flipLines: new Set(opts.flipLines || []),     // line numbers to corrupt (crc error)
    holdOnArm: opts.holdOnArm === undefined ? 1 : opts.holdOnArm, arms: 0, link: null, t: 10
  };
  const say = (s) => setImmediate(() => { m.inFlight = false; m.t += 0.003; m.link.feed(`${m.t.toFixed(3)} ${s}`); });
  const hex = (n) => (n >>> 0).toString(16);
  m.write = (text) => {
    const n = m.lineCount++;
    if (text.length >= 64) m.violations.push(`line ${n}: ${text.length} bytes`);
    if (!text.endsWith('\n') || text.indexOf('\n') !== text.length - 1) m.violations.push(`line ${n}: not exactly one line`);
    if (text.includes('\r')) m.violations.push(`line ${n}: contains \\r`);
    if (m.inFlight) m.violations.push(`line ${n}: sent before the reply to the previous line`);
    if (m.dropLines.has(n)) { m.dropLines.delete(n); return Promise.resolve(); }   // lost: no reply
    let l = text.trim();
    if (m.flipLines.has(n)) { m.flipLines.delete(n); l = l.replace(/(ota d \S{4})(\S)/, (s, a, c) => a + (c === 'A' ? 'B' : 'A')); }
    m.inFlight = true;
    handle(l);
    return Promise.resolve();
  };
  function handle(l) {
    if (!m.otaSupported) return say(`cmd: unknown "${l}" (try help)`);
    const [, sub = 'status', ...a] = l.split(/\s+/);
    const h = a.map((x) => parseInt(x, 16));
    if (sub === 'status') {
      say(`ota: running ${hex(m.running)} state=${m.state} next=0 total=${hex(m.total)}`);
      say(`ota: flash id=${m.flashId} capacity=100000`);
      say(`ota: slot A 11000 invalid head=00000000`);
      say(`ota: slot B 86000 valid version=${m.runVersion} size=68797 enc_crc=bdef (running)`);
    } else if (sub === 'abort') {
      m.state = 0; m.need = 0; say('ota: aborted');
    } else if (sub === 'begin') {
      if (h[0] > O.SLOT_MAX) return say('ota: begin ERR -3');
      m.state = 1; m.total = h[0]; m.crc = h[1]; m.target = 0x11000; m.written = new Uint8Array(h[0]);
      say(`ota: begin ok target=${hex(m.target)} total=${hex(h[0])} version=${m.runVersion + 1}`);
    } else if (sub === 'w') {
      m.off = h[0]; m.need = h[1]; m.wcrc = h[2]; m.have = 0; m.buf = new Uint8Array(h[1]);
      say('ota: d 0');
    } else if (sub === 'd') {
      if (!m.need) { m.inFlight = false; return; }
      const b = Buffer.from(a[0], 'base64');
      if (b.length > m.need) { m.need = 0; return say(`ota: w ${hex(m.off)} ERR overrun`); }
      m.buf.set(b, m.have); m.have += b.length; m.need -= b.length;
      if (m.need) return say(`ota: d ${hex(m.have)}`);
      if (O.crc32(m.buf) !== m.wcrc) return say(`ota: w ${hex(m.off)} ERR crc`);
      m.written.set(m.buf, m.off);
      say(`ota: w ${hex(m.off)} ok`);
    } else if (sub === 'end') {
      const c = O.checkImage(m.written);
      if (O.crc32(m.written) !== m.crc || !c.ok) return say('ota: end ERR -5');
      m.state = 3;
      say(`ota: end ok verified target=${hex(m.target)} version=${m.runVersion + 1} (6498 ms)`);
    } else if (sub === 'commit') {
      if (m.state !== 3) return say('ota: commit ERR not verified');
      m.arms++;
      say('ota: confirm: hold View+Menu for 2 s on the controller (30 s)');
      setTimeout(() => {
        if (m.arms >= m.holdOnArm) say(`ota: commit ok slot=${hex(m.target)} version=${m.runVersion + 1}, rebooting`);
        else say('ota: confirm timed out (send ota commit again)');
      }, 20);
    } else {
      say('ota: usage: ota [status|begin|w|end|commit|abort|rd]');
    }
  }
  m.link = O.createLink(m.write);
  return m;
}

async function offline() {
  await test('crc16 XMODEM and crc32 zlib check values', () => {
    assert.strictEqual(O.crc16(enc.encode('123456789')), 0x31C3);
    assert.strictEqual(O.crc32(enc.encode('123456789')), 0xCBF43926);
    assert.strictEqual(O.crc32(enc.encode('56789'), O.crc32(enc.encode('1234'))), 0xCBF43926);
  });

  await test('ENC keystream is its own inverse', () => {
    const b = enc.encode('the quick brown fox jumps over th');
    assert.deepStrictEqual(O.jlEnc(O.jlEnc(b, 0xFFFF), 0xFFFF), b);
  });

  if (fs.existsSync(STOCK)) {
    await test('stock backup: slot B header and image check', () => {
      const flash = new Uint8Array(fs.readFileSync(STOCK));
      const h = O.parseHeader(flash.subarray(0x86000, 0x86020));
      assert.deepStrictEqual(h, { dcrc: 0x99BF, encCrc: 0xBDEF, version: 0, size: 0x68797 });
      const c = O.checkImage(flash.slice(0x86000, 0x86000 + 32 + h.size));
      assert.ok(c.ok, c.error);
      assert.strictEqual(O.parseHeader(flash.subarray(0x11000, 0x11020)), null, 'stock slot A is not valid');
    });
  } else {
    console.log('skip stock backup (not on this machine)');
  }

  if (fs.existsSync(BUILD)) {
    await test('build/g7pro-slot.bin passes the image check', () => {
      const c = O.checkImage(new Uint8Array(fs.readFileSync(BUILD)));
      assert.ok(c.ok, c.error);
    });
  }

  await test('damaged, cut short and foreign files are refused in plain words', () => {
    const img = makeImage(5000);
    assert.ok(O.checkImage(img).ok);
    const flip = img.slice(); flip[3000] ^= 1;
    assert.match(O.checkImage(flip).error, /damaged/);
    assert.match(O.checkImage(img.slice(0, 4000)).error, /cut short/);
    const longer = new Uint8Array(img.length + 1); longer.set(img);
    assert.match(O.checkImage(longer).error, /cut short or has extra/);
    assert.match(O.checkImage(new Uint8Array(5000)).error, /not a controller firmware/);
    assert.match(O.checkImage(new Uint8Array(10)).error, /between/);
    assert.match(O.checkImage(new Uint8Array(O.SLOT_MAX + 1)).error, /between/);
  });

  await test('every protocol line fits one short USB packet', () => {
    assert.strictEqual(O.line('ota d', 'A'.repeat(56)).length, 63);
    assert.throws(() => O.line('ota d', 'A'.repeat(57)));
    assert.strictEqual(O.line('ota', 'status'), 'ota status\n');
  });

  await test('status parses slots, flash id and the running slot', async () => {
    const m = mockController();
    const st = await O.status(m.link);
    assert.strictEqual(st.supported, true);
    assert.strictEqual(st.flashId, 'cd7114');
    assert.strictEqual(st.runningSlot, 'B');
    assert.deepStrictEqual(st.slots.A, { valid: false, head: '00000000', running: false });
    assert.deepStrictEqual(st.slots.B, { valid: true, version: 0, size: 0x68797, encCrc: 0xBDEF, running: true });
    assert.deepStrictEqual(O.preflight(st), []);
  });

  await test('firmware without the update and other devices are refused', async () => {
    const mute = mockController();
    mute.link = O.createLink(() => {});                 // nothing comes back
    assert.match(O.preflight(await O.status(mute.link))[0], /did not answer/);
    const old = await O.status(mockController({ otaSupported: false }).link);
    assert.strictEqual(old.supported, false);
    assert.match(O.preflight(old)[0], /no USB update/);
    const other = await O.status(mockController({ flashId: '856013' }).link);
    assert.match(O.preflight(other)[0], /not the controller/);
  });

  await test('update: 3 sectors + a short one, one line in flight, image arrives intact', async () => {
    const m = mockController();
    const c = O.checkImage(makeImage(3 * 4096 + 1000 - 32));
    const seen = [];
    const r = await O.writeImage(m.link, c, { onProgress: (p) => seen.push(p) });
    assert.deepStrictEqual(m.violations, []);
    assert.deepStrictEqual(m.written, c.bytes);
    assert.strictEqual(r.slot, 'A');
    assert.strictEqual(r.version, 1);
    assert.deepStrictEqual(seen.filter((p) => p.phase === 'write').map((p) => p.done), [4096, 8192, 12288, 13288]);
    assert.strictEqual(seen[seen.length - 1].phase, 'verify');
  });

  await test('a lost line and a corrupted line are resent, nothing else', async () => {
    // line 0 abort, 1 begin, 2 "ota w 0", 3.. data; sector 1 starts at 2 + 99
    const m = mockController({ dropLines: [10], flipLines: [2 + 99 + 5] });
    const c = O.checkImage(makeImage(2 * 4096 - 32, 0, 7));
    await O.writeImage(m.link, c, { retryPauseMs: 10 });
    assert.deepStrictEqual(m.violations, []);
    assert.deepStrictEqual(m.written, c.bytes);
  });

  await test('cancel stops the update and aborts on the controller', async () => {
    const m = mockController();
    const ac = new AbortController();
    const c = O.checkImage(makeImage(4 * 4096));
    let err = null;
    try {
      await O.writeImage(m.link, c, { signal: ac.signal, onProgress: (p) => { if (p.done >= 8192) ac.abort(); } });
    } catch (e) { err = e; }
    assert.strictEqual(err && err.name, 'AbortError');
    await new Promise((r) => setTimeout(r, 20));
    assert.strictEqual(m.state, 0, 'controller session aborted');
  });

  await test('commit re-arms the confirm window until View+Menu is held', async () => {
    const m = mockController({ holdOnArm: 3 });
    const c = O.checkImage(makeImage(1000));
    await O.writeImage(m.link, c);
    const arms = [];
    const ok = await O.commit(m.link, { onArmed: (left) => arms.push(left) });
    assert.match(ok, /^commit ok slot=11000 version=1/);
    assert.strictEqual(arms.length, 3);
  });

  await test('commit gives up after the wait with nothing installed', async () => {
    const m = mockController({ holdOnArm: 99 });
    await O.writeImage(m.link, O.checkImage(makeImage(1000)));
    await assert.rejects(O.commit(m.link, { waitMs: 50 }), /not held in time/);
  });

  await test('commit before a verified write is refused', async () => {
    await assert.rejects(O.commit(mockController().link), /refused to install/);
  });
}

/* ---- live: the same code against the controller's console ---------------- */
function openPort() {
  const dev = fs.readdirSync('/dev').filter((f) => f.startsWith('cu.usbmodemG7PRO')).sort()[0];
  if (!dev) throw new Error('no /dev/cu.usbmodemG7PRO*: is the controller on USB in custom firmware?');
  const fd = fs.openSync(`/dev/${dev}`, fs.constants.O_RDWR | fs.constants.O_NOCTTY | fs.constants.O_NONBLOCK);
  // Raw, no output processing: "\n" must stay one byte (no "\r\n").  stty
  // opens its own handle (-f): handing it our fd as stdin would clear
  // O_NONBLOCK on it (shared file status) and the read poll below would block.
  // The settings stay while our fd is open.
  const r = spawnSync('stty', ['-f', `/dev/${dev}`, 'raw', '-echo', '-opost', 'clocal', 'cread'], { stdio: ['ignore', 'ignore', 'pipe'], timeout: 5000 });
  if (r.status !== 0) throw new Error(`stty: ${r.stderr}`);
  let link = null, buf = '';
  const chunk = Buffer.alloc(4096);
  const timer = setInterval(() => {
    for (;;) {
      let n = 0;
      try { n = fs.readSync(fd, chunk, 0, chunk.length, null); } catch (e) { if (e.code === 'EAGAIN') break; throw e; }
      if (n <= 0) break;
      buf += chunk.toString('latin1', 0, n);
    }
    let i;
    while ((i = buf.indexOf('\n')) >= 0) {
      const l = buf.slice(0, i); buf = buf.slice(i + 1);
      if (process.env.G7_OTA_TRACE) console.log(`< ${l.trim()}`);
      if (link) link.feed(l);
    }
  }, 5);
  const write = (text) => {
    let b = Buffer.from(text, 'latin1');
    while (b.length) {
      try { const n = fs.writeSync(fd, b); b = b.subarray(n); } catch (e) { if (e.code !== 'EAGAIN') throw e; }
    }
  };
  link = O.createLink(write);
  return { link, dev, close() { clearInterval(timer); fs.closeSync(fd); } };
}

async function live(sendFile) {
  const p = openPort();
  try {
    await new Promise((r) => setTimeout(r, 300));
    let st = null;
    await test(`live: status on ${p.dev}`, async () => {
      st = await O.status(p.link);
      console.log(`     running slot ${st.runningSlot}, flash ${st.flashId}, A ${JSON.stringify(st.slots.A)}, B ${JSON.stringify(st.slots.B)}`);
      assert.deepStrictEqual(O.preflight(st), []);
    });
    if (sendFile && st) {
      await test(`live: write + verify ${path.basename(sendFile)} into the spare slot (no commit)`, async () => {
        const c = O.checkImage(new Uint8Array(fs.readFileSync(sendFile)));
        assert.ok(c.ok, c.error);
        let last = 0;
        const r = await O.writeImage(p.link, c, {
          onProgress: (q) => {
            if (q.phase === 'verify') console.log('     verifying on the controller');
            else if (q.done - last >= 0x10000 || q.done === q.total) { last = q.done; console.log(`     ${Math.round(100 * q.done / q.total)}%  ${(q.rate / 1024).toFixed(1)} KiB/s`); }
          }
        });
        console.log(`     verified in slot ${r.slot} as version ${r.version} after ${r.seconds.toFixed(0)} s; not committed`);
        p.link.send(O.line('ota', 'abort'));
        await new Promise((res) => setTimeout(res, 300));
      });
    }
  } finally {
    p.close();
  }
}

(async () => {
  const args = process.argv.slice(2);
  await offline();
  if (args.includes('--live')) {
    const i = args.indexOf('--send');
    const file = i >= 0 ? (args[i + 1] && !args[i + 1].startsWith('--') ? args[i + 1] : BUILD) : null;
    await live(file);
  }
  console.log(failed ? `${failed} FAILED` : 'all passed');
  process.exit(failed ? 1 : 0);
})();
