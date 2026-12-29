/* G7 Pro two-slot firmware update over the controller's USB console.
 * Same protocol and limits as scripts/g7-ota.py (notes/27, firmware side
 * impl/g7pro-fw/src/target/g7_ota_target.c).  Works in the browser
 * (window.G7Ota, Web Serial) and in node (module.exports, tests).
 *
 * The caller provides a link: createLink(write) where write(text) sends the
 * text's bytes unchanged, and calls link.feed(line) for every console line
 * received.  Nothing here touches the port itself. */
(function (root) {
  'use strict';

  const HDR = 32;
  const SLOT_MAX = 0x75000;          // one app slot (include/g7_ota.h)
  const SECTOR = 0x1000;
  const LINE_BYTES = 42;             // 56 base64 chars: "ota d " + 56 + "\n" = 63 bytes
  const PACKET = 64;                 // USB max packet; every line stays below it
  const CONTROLLER_FLASH_ID = 'cd7114';
  const SLOT_NAME = { 0x11000: 'A', 0x86000: 'B' };

  const hex = (n) => (n >>> 0).toString(16);
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

  // ---- checksums and the JieLi header coding --------------------------------
  function crc16(b, crc = 0) {         // CRC-16/XMODEM, as UBOOT and g7image.py
    for (let i = 0; i < b.length; i++) {
      crc ^= b[i] << 8;
      for (let k = 0; k < 8; k++) crc = crc & 0x8000 ? ((crc << 1) ^ 0x1021) & 0xFFFF : (crc << 1) & 0xFFFF;
    }
    return crc;
  }

  const CRC32_TABLE = (() => {
    const t = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
      t[n] = c >>> 0;
    }
    return t;
  })();
  function crc32(b, crc = 0) {         // zlib crc32, chainable
    let c = ~crc >>> 0;
    for (let i = 0; i < b.length; i++) c = CRC32_TABLE[(c ^ b[i]) & 0xFF] ^ (c >>> 8);
    return ~c >>> 0;
  }

  function jlEnc(b, key) {             // ENC keystream (self-inverse), returns a copy
    const out = Uint8Array.from(b);
    for (let i = 0; i < out.length; i++) {
      out[i] ^= key & 0xFF;
      key = ((key << 1) ^ (key & 0x8000 ? 0x1021 : 0)) & 0xFFFF;
    }
    return out;
  }

  const rd16 = (d, o) => d[o] | (d[o + 1] << 8);
  const rd32 = (d, o) => (d[o] | (d[o + 1] << 8) | (d[o + 2] << 16) | (d[o + 3] << 24)) >>> 0;

  /* 32 stored header bytes -> {dcrc, encCrc, version, size}, or null
   * (same checks as g7_ota_hdr_parse). */
  function parseHeader(raw) {
    if (!raw || raw.length < HDR) return null;
    const d = jlEnc(raw.subarray(0, HDR), 0xFFFF);
    if (crc16(d.subarray(2, HDR)) !== rd16(d, 0)) return null;
    if (d[12] !== 0xFF || d[13] !== 0xFF || rd16(d, 14) !== 0xFFFF) return null;
    for (let i = 16; i < HDR; i++) if (d[i] !== 0xFF) return null;
    const size = rd32(d, 8);
    if (size < HDR || size > SLOT_MAX - HDR) return null;
    return { dcrc: rd16(d, 2), encCrc: rd16(d, 4), version: rd16(d, 6), size };
  }

  /* A slot image (build/g7pro-slot.bin: header + stream) -> details, or
   * { ok: false, error } in plain words. */
  function checkImage(bytes) {
    const b = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    if (b.length < 2 * HDR || b.length > SLOT_MAX) {
      return { ok: false, error: `This file is ${b.length} bytes; controller firmware is between 64 bytes and 468 KB. Choose g7pro-slot.bin.` };
    }
    const h = parseHeader(b);
    if (!h) return { ok: false, error: 'This is not a controller firmware file (no valid slot header). Choose g7pro-slot.bin.' };
    if (h.size + HDR !== b.length) return { ok: false, error: 'The firmware file is cut short or has extra bytes at the end.' };
    if (crc16(b.subarray(HDR)) !== h.encCrc) return { ok: false, error: 'The firmware file is damaged (checksum mismatch).' };
    return { ok: true, bytes: b, size: b.length, version: h.version, encCrc: h.encCrc, crc32: crc32(b) };
  }

  function b64(u8) {
    let s = '';
    for (let i = 0; i < u8.length; i++) s += String.fromCharCode(u8[i]);
    return btoa(s);
  }

  /* One console line as one short USB packet (at most 63 bytes, "\n" only).
   * Measured limits of the firmware's CDC receive (notes/27): the packet
   * after a full 64-byte packet stalls until the console's jam healer drops
   * it, and streamed lines jam the same way.  So every line stays shorter than
   * a packet and only one is in flight. */
  function line(cmd, args) {
    const s = args === undefined || args === '' ? `${cmd}\n` : `${cmd} ${args}\n`;
    if (s.length >= PACKET) throw new Error('line too long for one short packet');
    return s;
  }

  // ---- link: request/response over console lines ------------------------------
  function createLink(write) {
    let waiters = [];
    const link = {
      /* Every received console line ("12.345 ota: ...") goes here. */
      feed(raw) {
        const l = String(raw).trim();
        if (!l) return;
        for (const w of waiters.slice()) w.onLine(l);
      },
      /* Register first, then send: the reply can never slip past.  Resolves
       * with the regex match, or null after ms. */
      ask(text, re, ms) {
        return new Promise((resolve, reject) => {
          const w = {
            onLine(l) {
              const m = re.exec(l);
              if (m) { done(); resolve(m); }
            }
          };
          const timer = setTimeout(() => { done(); resolve(null); }, ms);
          const done = () => { clearTimeout(timer); waiters = waiters.filter((x) => x !== w); };
          waiters.push(w);
          if (text) Promise.resolve(write(text)).catch((e) => { done(); reject(e); });
        });
      },
      /* Send text, gather the reply lines matching keep until one matches stop
       * (or ms). */
      collect(text, keep, stop, ms) {
        return new Promise((resolve, reject) => {
          const got = [];
          const w = {
            onLine(l) {
              if (keep.test(l)) got.push(l);
              if (stop.test(l)) { done(); resolve(got); }
            }
          };
          const timer = setTimeout(() => { done(); resolve(got); }, ms);
          const done = () => { clearTimeout(timer); waiters = waiters.filter((x) => x !== w); };
          waiters.push(w);
          if (text) Promise.resolve(write(text)).catch((e) => { done(); reject(e); });
        });
      },
      send(text) { return write(text); }
    };
    return link;
  }

  // ---- protocol -----------------------------------------------------------------
  /* `ota status` -> { supported, running, runningSlot, flashId, capacity,
   * state, slots: { A: {valid, version, ...}, B: ... } } */
  async function status(link) {
    const got = await link.collect(line('ota', 'status'), /ota: |cmd: unknown "ota/,
                                   /ota: slot B |ota: flash not ready|cmd: unknown "ota/, 4000);
    const st = { answered: got.length > 0, supported: false, running: null, runningSlot: null,
                 flashId: null, capacity: null, state: null, ready: true, slots: {} };
    for (const l of got) {
      let m;
      if (/cmd: unknown "ota/.test(l)) return st;
      if ((m = /ota: running ([0-9a-f]+) state=(\d+)/.exec(l))) {
        st.supported = true;
        st.running = parseInt(m[1], 16);
        st.runningSlot = SLOT_NAME[st.running] || null;
        st.state = Number(m[2]);
      } else if ((m = /ota: flash id=([0-9a-f]+) capacity=([0-9a-f]+)/.exec(l))) {
        st.flashId = m[1];
        st.capacity = parseInt(m[2], 16);
      } else if (/ota: flash not ready/.test(l)) {
        st.ready = false;
      } else if ((m = /ota: slot ([AB]) ([0-9a-f]+) (?:valid version=(\d+) size=([0-9a-f]+) enc_crc=([0-9a-f]+)|invalid head=([0-9a-f]+))( \(running\))?/.exec(l))) {
        st.slots[m[1]] = m[3] !== undefined
          ? { valid: true, version: Number(m[3]), size: parseInt(m[4], 16), encCrc: parseInt(m[5], 16), running: !!m[7] }
          : { valid: false, head: m[6], running: !!m[7] };
      }
    }
    return st;
  }

  /* Problems that rule out an install, in plain words ([] = fine).  Every
   * error the functions below throw leaves the running firmware in place,
   * except one with maybeInstalled set (the switch failed part way). */
  function preflight(st) {
    if (!st.answered) return ['The controller did not answer. Unplug the USB cable, plug it back in, then click Connect.'];
    if (!st.supported) return ['This controller firmware has no USB update yet. Install it once the usual way (dev-cycle), then updates work from here.'];
    const p = [];
    if (st.flashId !== CONTROLLER_FLASH_ID) p.push(`This is not the controller (flash ${st.flashId || 'unknown'}, expected ${CONTROLLER_FLASH_ID}). Only the controller can be updated here.`);
    if (!st.ready) p.push('The controller could not open its flash memory.');
    if (!st.runningSlot) p.push('The controller did not report which slot it runs from.');
    return p;
  }

  /* One sector, stop-and-wait: the device acks every line ("ota: d <bytes>")
   * and the next line goes out only then.  Returns "ok" or the error text. */
  async function sendSector(link, off, chunk) {
    const lines = [line('ota w', `${hex(off)} ${hex(chunk.length)} ${hex(crc32(chunk))}`)];
    for (let i = 0; i < chunk.length; i += LINE_BYTES) lines.push(line('ota d', b64(chunk.subarray(i, i + LINE_BYTES))));
    for (let k = 0; k < lines.length; k++) {
      const last = k === lines.length - 1;
      const re = last ? new RegExp(`ota: w ${hex(off)} (ok|ERR.*)$`)
                      : new RegExp(`ota: (?:d ${hex(k * LINE_BYTES)}|w ${hex(off)} (ERR.*))$`);
      const m = await link.ask(lines[k], re, last ? 10000 : 2000);
      if (!m) return 'no reply';
      if (m[1]) return m[1];
    }
    return 'no result';
  }

  function checkAbort(signal) {
    if (signal && signal.aborted) {
      const e = new Error('Cancelled');
      e.name = 'AbortError';
      throw e;
    }
  }

  /* Write the image into the spare slot and verify it on the controller.
   * Installs nothing: commit() does that.  onProgress({done, total, rate,
   * phase}) with phase 'write' | 'verify'.  Throws Error with a plain message;
   * on any failure the running firmware is untouched. */
  async function writeImage(link, img, { onProgress, signal, retryPauseMs = 4000 } = {}) {
    const data = img.bytes;
    await link.send(line('ota', 'abort'));           // drop any half-finished session
    await sleep(400);
    checkAbort(signal);
    const m = await link.ask(line('ota begin', `${hex(data.length)} ${hex(img.crc32)}`),
                             /ota: begin (ok target=(\w+).*version=(\d+)|ERR.*)/, 5000);
    if (!m) throw new Error('The controller did not answer the update request.');
    if (!m[1].startsWith('ok')) throw new Error(`The controller refused the update (${m[1]}).`);
    const target = parseInt(m[2], 16), version = Number(m[3]);
    const t0 = Date.now();
    try {
      for (let off = 0; off < data.length; off += SECTOR) {
        const chunk = data.subarray(off, off + SECTOR);
        let why = '';
        for (let attempt = 0; attempt < 3; attempt++) {
          checkAbort(signal);
          why = await sendSector(link, off, chunk);
          if (why === 'ok') break;
          await sleep(retryPauseMs);                 // let a timeout or a console heal pass
        }
        if (why !== 'ok') throw new Error(`Writing failed at ${hex(off)} (${why}).`);
        const done = off + chunk.length;
        if (onProgress) onProgress({ phase: 'write', done, total: data.length, rate: done / Math.max((Date.now() - t0) / 1000, 0.001) });
      }
      checkAbort(signal);
      if (onProgress) onProgress({ phase: 'verify', done: data.length, total: data.length, rate: 0 });
      const e = await link.ask(line('ota', 'end'), /ota: end (ok.*|ERR.*)/, 60000);
      if (!e) throw new Error('The controller did not finish checking the new firmware.');
      if (!e[1].startsWith('ok')) throw new Error(`The new firmware did not check out on the controller (${e[1]}).`);
    } catch (err) {
      try { await link.send(line('ota', 'abort')); } catch (e2) { /* port gone */ }
      throw err;
    }
    return { target, slot: SLOT_NAME[target] || hex(target), version, seconds: (Date.now() - t0) / 1000 };
  }

  /* Ask the controller to install the verified image.  It does so only when
   * the user holds View + Menu for 2 s; the firmware's 30 s window is re-armed
   * until waitMs has passed.  onArmed(msLeft) on every (re-)arm.  Resolves
   * with the "commit ok" line; the controller restarts right after. */
  async function commit(link, { waitMs = 300000, onArmed, signal } = {}) {
    const deadline = Date.now() + waitMs;
    for (;;) {
      checkAbort(signal);
      const a = await link.ask(line('ota', 'commit'), /ota: (confirm:.*|commit ERR.*)/, 5000);
      if (!a) throw new Error('The controller did not answer the install request.');
      if (!a[1].startsWith('confirm')) throw new Error(`The controller refused to install (${a[1]}).`);
      if (onArmed) onArmed(Math.max(0, deadline - Date.now()));
      // Wait in short slices so a cancel is noticed quickly.
      let r = null;
      const until = Date.now() + 40000;
      while (!r && Date.now() < until) {
        checkAbort(signal);
        r = await link.ask(null, /ota: (commit ok.*|commit ERR.*|confirm timed out.*)/, 1000);
      }
      if (r && r[1].startsWith('commit ok')) return r[1];
      if (r && r[1].startsWith('commit ERR')) {
        const e = new Error(`Installing failed (${r[1]}).`);
        e.maybeInstalled = true;       // the switch itself failed part way: check the slots
        throw e;
      }
      if (Date.now() >= deadline) throw new Error('View + Menu was not held in time.');
    }
  }

  const api = { HDR, SLOT_MAX, SECTOR, LINE_BYTES, PACKET, CONTROLLER_FLASH_ID,
                crc16, crc32, jlEnc, parseHeader, checkImage, line, createLink,
                status, preflight, sendSector, writeImage, commit };
  root.G7Ota = api;
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
})(typeof window !== 'undefined' ? window : globalThis);
