# /// script
# requires-python = ">=3.10"
# dependencies = ["playwright"]
# ///
"""Drive the real workbench page (tools/g7-workbench) against the live controller.

A fake `navigator.serial` is injected into headless Chromium and bridged to the
CDC tty, so the page's own JS (pushConfig, cdcAsk, parseIncomingCdcLine, ...)
runs unmodified against the device. Every status-log message is recorded.

  uv run probes/wb_serial_harness.py --step "click:#btn-conn-cdc" --step wait:3 \
      --step "click:[data-gmode=MOUSE]" --step wait:4 [--step "js:expr"]
"""
import argparse, asyncio, glob, os, sys, threading, functools, http.server, socketserver, termios

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WB = os.path.join(ROOT, "tools", "g7-workbench")

INIT_JS = r"""
(() => {
  window.__logs = [];
  const port = {
    async open() { await window.__serOpen(); port.readable = mkReadable(); },
    async close() {},
    readable: null,
    writable: new WritableStream({
      async write(chunk) { await window.__serWrite(String.fromCharCode(...chunk)); }
    }),
  };
  function mkReadable() { return new ReadableStream({
      async pull(ctl) {
        for (;;) {
          const s = await window.__serRead();
          if (s) { ctl.enqueue(new Uint8Array([...atob(s)].map(c => c.charCodeAt(0)))); return; }
        }
      }
    }); }
  Object.defineProperty(navigator, 'serial', { value: {
    requestPort: async () => port, getPorts: async () => [port],
    addEventListener() {}, removeEventListener() {},
  }});
  document.addEventListener('DOMContentLoaded', () => {
    const el = document.getElementById('cdc-log');
    if (el) new MutationObserver(() => window.__logs.push(el.textContent)).observe(el, {childList: true, subtree: true, characterData: true});
  });
})();
"""


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--step", action="append", default=[])
    ap.add_argument("--port")
    ap.add_argument("--show-telemetry", action="store_true")
    a = ap.parse_args()
    dev = a.port or (sorted(glob.glob("/dev/cu.usbmodemG7PRO*")) or [None])[0]
    if not dev:
        sys.exit("no controller CDC port")

    httpd = socketserver.TCPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=WB))
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{httpd.server_address[1]}/index.html"

    fd = None
    rx = []

    def opener():
        nonlocal fd
        fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        t = termios.tcgetattr(fd)
        t[3] &= ~(termios.ICANON | termios.ECHO)
        termios.tcsetattr(fd, termios.TCSANOW, t)

    import base64
    from playwright.async_api import async_playwright

    async def ser_open():
        opener()

    async def ser_write(s):
        os.write(fd, s.encode("latin-1"))
        sent.append(s)

    async def ser_read():
        for _ in range(10):
            try:
                d = os.read(fd, 4096)
                if d:
                    rx.append(d)
                    return base64.b64encode(d).decode()
            except BlockingIOError:
                pass
            await asyncio.sleep(0.01)
        return ""

    sent = []
    async with async_playwright() as p:
        b = await p.chromium.launch(executable_path=(sorted(glob.glob(os.path.expanduser("~/Library/Caches/ms-playwright/chromium_headless_shell-*/*/chrome-headless-shell"))) or [None])[-1])
        pg = await b.new_page()
        pg.on("console", lambda m: print("  console:", m.text) if m.type in ("error", "warning") else None)
        pg.on("pageerror", lambda e: print("  PAGEERROR:", e))
        await pg.expose_function("__serOpen", ser_open)
        await pg.expose_function("__serWrite", ser_write)
        await pg.expose_function("__serRead", ser_read)
        await pg.add_init_script(INIT_JS)
        await pg.goto(url)
        await pg.wait_for_timeout(800)
        for st in a.step:
            kind, _, arg = st.partition(":")
            if kind == "click":
                await pg.click(arg)
            elif kind == "wait":
                await pg.wait_for_timeout(float(arg) * 1000)
            elif kind == "js":
                print("  js =>", await pg.evaluate(arg))
        logs = await pg.evaluate("window.__logs")
        badge = await pg.evaluate("document.getElementById('state-badge').textContent")
        await b.close()
    print("--- status log ---")
    last = None
    for l in logs:
        if l != last and (a.show_telemetry or " gyro: " not in l):
            print(" ", l)
        last = l
    print("--- badge:", badge)
    print("--- sent:", [s.strip()[:40] for s in sent if not s.startswith("cfg w")], f"(+{sum(s.startswith('cfg w') for s in sent)} cfg w)")
    txt = b"".join(rx).decode(errors="replace").splitlines()
    print("--- rx bytes:", sum(map(len, rx)), "first:", txt[:3])
    print("--- device cfg lines ---")
    for l in txt:
        if "cfg:" in l and "cfg: ok" not in l:
            print(" ", l)


asyncio.run(main())
