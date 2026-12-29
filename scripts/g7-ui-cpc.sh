#!/usr/bin/env bash
# Install or update the G7 Pro workbench (tools/g7-workbench) on the Windows
# PC "cpc", so the controller can be configured there too. Re-run after any
# workbench change. On cpc: Start menu / Desktop "G7 Workbench" (opens it in
# Edge or Chrome as an app window); the server is the scheduled task
# "G7 Workbench server" on 127.0.0.1:8765, started at logon; logs go to
# %LOCALAPPDATA%\G7Workbench\logs.
#
#   scripts/g7-ui-cpc.sh            copy files, (re)install, verify
#   CPC_HOST=other scripts/g7-ui-cpc.sh
#
# Login uses the key file, not the 1Password agent (whose approval prompt
# stalls unattended runs); override with CPC_SSH_OPTS.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST="${CPC_HOST:-cpc}"
read -r -a OPTS <<<"${CPC_SSH_OPTS:--o IdentityAgent=none -o IdentitiesOnly=yes -i $HOME/.ssh/id_ed25519 -o BatchMode=yes -o ConnectTimeout=10 -o LogLevel=ERROR}"
REMOTE='AppData/Local/G7Workbench'            # relative to the user's home on cpc
FILES=(index.html g7cfg.js g7ota.js track.html)

rsh() { ssh -x -a -T "${OPTS[@]}" "$HOST" 'powershell -NoProfile -ExecutionPolicy Bypass -Command -'; }

echo "== $HOST: folders"
rsh <<'PS'
$r = Join-Path $env:LOCALAPPDATA 'G7Workbench'
New-Item -ItemType Directory -Force -Path "$r\www", "$r\logs" | Out-Null
PS

echo "== copy"
scp -q "${OPTS[@]}" "${FILES[@]/#/$ROOT/tools/g7-workbench/}" "$HOST:$REMOTE/www/"
scp -q "${OPTS[@]}" "$ROOT/scripts/cpc/g7wb_server.py" "$ROOT/scripts/cpc/install-workbench.ps1" "$HOST:$REMOTE/"

echo "== install"
# as a file: `-Command -` reads stdin line by line and can split multi-line blocks
ssh -x -a -T "${OPTS[@]}" "$HOST" \
    'powershell -NoProfile -ExecutionPolicy Bypass -File $env:LOCALAPPDATA\G7Workbench\install-workbench.ps1'

echo "== verify (served files = this checkout)"
fail=0
for f in "${FILES[@]}"; do
    want="$(shasum -a 256 "$ROOT/tools/g7-workbench/$f" | cut -c1-64)"
    got="$(printf '%s\n' "\$b = (Invoke-WebRequest -UseBasicParsing -Uri 'http://127.0.0.1:8765/$f').RawContentStream.ToArray()" \
        '([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString("x2") }) -join ""' | rsh | tr -d '\r')"
    if [ "$got" = "$want" ]; then echo "ok   $f ${want:0:12}"; else echo "FAIL $f served=${got:0:12} local=${want:0:12}"; fail=1; fi
done
exit $fail
