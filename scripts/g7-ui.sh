#!/usr/bin/env bash
# Launch or drive the G7 Pro browser workbench (tools/g7-workbench/index.html)
# and push live operator input prompts from the CLI or an agent.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WB_DIR="$ROOT/tools/g7-workbench"
PORT="${G7_UI_PORT:-8765}"
PID_FILE="${TMPDIR:-/tmp}/g7-workbench-${PORT}.pid"
# macOS: the server runs as a launchd job (kept alive, restarted if it dies),
# because a process started from a short-lived agent/tool shell gets killed
# with it even when detached (seen 2026-12-24).
LAUNCH_LABEL="local.g7.workbench.${PORT}"
SERVER_LOG="${TMPDIR:-/tmp}/opencode/g7-workbench-server.log"

# Static server with `Cache-Control: no-store`: plain `python -m http.server`
# sends only Last-Modified, so Chrome may serve a stale index.html/g7cfg.js
# after a firmware/UI change (seen 2026-12-22: gyro preview never sent).
# POST /track-result (track.html) is saved to $TMPDIR/opencode/g7-track-*.json.
# POST /wb-log (workbench console + every CDC line in/out) is appended to
# $TMPDIR/opencode/g7-wb-YYYYMMDD.log.  GET/HEAD /g7pro-slot.bin is the newest
# firmware build (impl/g7pro-fw/build), offered by the Firmware page.
# X-G7-Track is the server version: an older server is replaced on the next
# launch.
serve_nostore() {
    python3 - "$WB_DIR" "$PORT" "${TMPDIR:-/tmp}/opencode" <<'PY'
import functools, http.server, os, sys, time
try:
    os.setsid()          # own session: survives the launching shell's process group
except OSError:
    pass
OUT = sys.argv[3]
BUILD = os.path.normpath(os.path.join(sys.argv[1], "..", "..", "impl", "g7pro-fw", "build"))
class H(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-G7-Track", "3")
        super().end_headers()
    def translate_path(self, path):
        if path.split("?", 1)[0] == "/g7pro-slot.bin":
            return os.path.join(BUILD, "g7pro-slot.bin")
        return super().translate_path(path)
    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        if self.path not in ("/track-result", "/wb-log") or not 0 < n <= 32 << 20:
            self.send_error(400); return
        data = self.rfile.read(n)
        os.makedirs(OUT, exist_ok=True)
        if self.path == "/wb-log":
            with open(os.path.join(OUT, time.strftime("g7-wb-%Y%m%d.log")), "ab") as fh:
                fh.write(data)
            self.send_response(204); self.end_headers()
            return
        f = os.path.join(OUT, time.strftime("g7-track-%Y%m%d-%H%M%S.json"))
        with open(f, "wb") as fh:
            fh.write(data)
        b = f.encode()
        self.send_response(200); self.send_header("Content-Length", str(len(b))); self.end_headers()
        self.wfile.write(b)
    def log_message(self, *a):
        pass
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2])),
    functools.partial(H, directory=sys.argv[1])).serve_forever()
PY
}

ensure_server() {
    local hdr
    if hdr="$(curl -sSfI "http://127.0.0.1:${PORT}/index.html" 2>/dev/null)"; then
        if grep -qi '^x-g7-track: 3' <<<"$hdr"; then
            return 0
        fi
        # an old caching server from a previous launch: replace it
        launchctl remove "$LAUNCH_LABEL" 2>/dev/null || true
        local pids
        pids="$(lsof -ti "tcp:${PORT}" -sTCP:LISTEN 2>/dev/null || true)"
        for pid in $pids; do
            if ps -o command= -p "$pid" | grep -qiE 'http.server|python'; then   # macOS: .../Python.app
                kill "$pid" 2>/dev/null || true
            fi
        done
        sleep 0.3
    fi
    mkdir -p "$(dirname "$SERVER_LOG")"
    if command -v launchctl >/dev/null 2>&1 && [ "$(uname -s)" = Darwin ]; then
        launchctl remove "$LAUNCH_LABEL" 2>/dev/null || true
        sleep 0.2
        launchctl submit -l "$LAUNCH_LABEL" -o "$SERVER_LOG" -e "$SERVER_LOG" -- \
            /usr/bin/env WB_DIR="$WB_DIR" PORT="$PORT" TMPDIR="${TMPDIR:-/tmp}" \
            /bin/bash -c "$(declare -f serve_nostore); serve_nostore"
    else
        # detached: it must outlive the shell that launched it
        WB_DIR="$WB_DIR" PORT="$PORT" nohup bash -c "$(declare -f serve_nostore); serve_nostore" </dev/null >>"$SERVER_LOG" 2>&1 &
        echo $! > "$PID_FILE"
        disown 2>/dev/null || true
    fi
    local i
    for i in 1 2 3 4 5 6 7 8 9 10; do
        curl -sSfI "http://127.0.0.1:${PORT}/index.html" >/dev/null 2>&1 && return 0
        sleep 0.3
    done
    echo "workbench server did not come up on port ${PORT} (log: $SERVER_LOG)" >&2
    return 1
}

urlencode() {
    python3 -c 'import sys, urllib.parse; print(urllib.parse.quote(sys.argv[1]))' "$1"
}

open_chrome() {
    local url="$1"
    if [ -d "/Applications/Google Chrome.app" ]; then
        open -a "Google Chrome" "$url"
    else
        open "$url"
    fi
}

cmd="${1:-open}"
shift || true

case "$cmd" in
    open|start)
        ensure_server
        if [ $# -gt 0 ]; then
            q="$(urlencode "$*")"
            url="http://127.0.0.1:${PORT}/index.html?prompt=${q}"
        else
            url="http://127.0.0.1:${PORT}/index.html"
        fi
        echo "G7 Workbench URL: $url"
        open_chrome "$url"
        ;;
    prompt)
        [ $# -gt 0 ] || {
            echo "usage: scripts/g7.sh ui-prompt '<instruction>' (e.g. 'rotate the sticks twice then A and then B')" >&2
            exit 2
        }
        ensure_server
        q="$(urlencode "$*")"
        url="http://127.0.0.1:${PORT}/index.html?prompt=${q}"
        echo "G7 Guided Input Prompt URL: $url"
        open_chrome "$url"
        ;;
    track)
        ensure_server
        url="http://127.0.0.1:${PORT}/track.html${1:+?$1}"
        echo "G7 tracking test URL: $url"
        open_chrome "$url"
        ;;
    url)
        ensure_server
        echo "http://127.0.0.1:${PORT}/index.html"
        ;;
    stop)
        launchctl remove "$LAUNCH_LABEL" 2>/dev/null || true
        if [ -f "$PID_FILE" ]; then
            kill "$(cat "$PID_FILE")" 2>/dev/null || true
            rm -f "$PID_FILE"
        fi
        echo "stopped G7 workbench server on port ${PORT}"
        ;;
    *)
        # If called directly as `scripts/g7-ui.sh "rotate the sticks..."`, treat as prompt
        ensure_server
        q="$(urlencode "$cmd $*")"
        url="http://127.0.0.1:${PORT}/index.html?prompt=${q}"
        echo "G7 Guided Input Prompt URL: $url"
        open_chrome "$url"
        ;;
esac
