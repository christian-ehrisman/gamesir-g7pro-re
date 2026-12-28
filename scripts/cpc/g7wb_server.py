"""G7 Pro workbench on Windows (cpc): static server + launcher.

    pythonw g7wb_server.py serve [port]   serve ./www on 127.0.0.1 (the
                                          "G7 Workbench server" scheduled task)
    pythonw g7wb_server.py open [page]    start the server task if it is not
                                          answering, then open the page in
                                          Edge/Chrome as an app window

Windows twin of serve_nostore in scripts/g7-ui.sh: Cache-Control: no-store,
X-G7-Track: 2, POST /wb-log and /track-result saved under ./logs.
Installed by scripts/g7-ui-cpc.sh (from the Mac).
"""
import functools, http.server, os, subprocess, sys, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
WWW = os.path.join(HERE, "www")
LOGS = os.path.join(HERE, "logs")
TASK = "G7 Workbench server"
PORT = 8765


class H(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-G7-Track", "2")
        super().end_headers()

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        if self.path not in ("/track-result", "/wb-log") or not 0 < n <= 32 << 20:
            self.send_error(400)
            return
        data = self.rfile.read(n)
        os.makedirs(LOGS, exist_ok=True)
        if self.path == "/wb-log":
            with open(os.path.join(LOGS, time.strftime("g7-wb-%Y%m%d.log")), "ab") as fh:
                fh.write(data)
            self.send_response(204)
            self.end_headers()
            return
        f = os.path.join(LOGS, time.strftime("g7-track-%Y%m%d-%H%M%S.json"))
        with open(f, "wb") as fh:
            fh.write(data)
        b = f.encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def log_message(self, *a):
        pass


def answering(port):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/index.html", timeout=1) as r:
            return r.headers.get("X-G7-Track") == "2"
    except OSError:
        return False


def browser():
    pf, pf86, la = (os.environ.get(k, "") for k in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"))
    for p in (rf"{pf}\Google\Chrome\Application\chrome.exe", rf"{pf86}\Google\Chrome\Application\chrome.exe",
              rf"{la}\Google\Chrome\Application\chrome.exe", rf"{pf86}\Microsoft\Edge\Application\msedge.exe",
              rf"{pf}\Microsoft\Edge\Application\msedge.exe"):
        if p and os.path.exists(p):
            return p
    return None


def open_page(page):
    if not answering(PORT):
        subprocess.run(["schtasks", "/run", "/tn", TASK], capture_output=True,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        for _ in range(30):
            if answering(PORT):
                break
            time.sleep(0.2)
    url = f"http://127.0.0.1:{PORT}/{page}"
    b = browser()
    if b:
        subprocess.Popen([b, f"--app={url}"])
    else:
        os.startfile(url)


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "open"
    if cmd == "serve":
        port = int(sys.argv[2]) if len(sys.argv) > 2 else PORT
        http.server.ThreadingHTTPServer(("127.0.0.1", port),
                                        functools.partial(H, directory=WWW)).serve_forever()
    else:
        open_page(sys.argv[2] if len(sys.argv) > 2 else "index.html")
