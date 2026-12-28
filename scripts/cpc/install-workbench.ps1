# Install the G7 Pro workbench for the logged-on user (run on cpc by
# scripts/g7-ui-cpc.sh after it copied www\ and g7wb_server.py into
# %LOCALAPPDATA%\G7Workbench). Idempotent: re-run to update.
#  - scheduled task "G7 Workbench server": at logon, hidden (pythonw), restarted if it dies
#  - shortcuts "G7 Workbench" (Desktop, Start menu): start the server if needed, open the page
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:LOCALAPPDATA 'G7Workbench'
$port = 8765
$task = 'G7 Workbench server'

$py = (& py -3 -c "import sys; print(sys.executable)").Trim()
$pyw = Join-Path (Split-Path $py) 'pythonw.exe'
if (-not (Test-Path $pyw)) { throw "no pythonw.exe next to $py" }
"python: $pyw"

# not $env:USERDOMAIN: over ssh it is WORKGROUP, which maps to no account
$user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$action = New-ScheduledTaskAction -Execute $pyw -Argument "`"$root\g7wb_server.py`" serve $port" -WorkingDirectory $root
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 5 `
    -RestartInterval (New-TimeSpan -Minutes 1) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName $task -Action $action -Trigger $trigger -Principal $principal `
    -Settings $settings -Force | Out-Null
"task: $task registered"

# replace a server that is already running (old files stay cached otherwise)
Stop-ScheduledTask -TaskName $task -ErrorAction SilentlyContinue
Get-NetTCPConnection -LocalPort $port -State Listen -ErrorAction SilentlyContinue | ForEach-Object {
    $p = Get-Process -Id $_.OwningProcess -ErrorAction SilentlyContinue
    if ($p -and $p.ProcessName -match '^pythonw?$') { Stop-Process -Id $p.Id -Force }
}
Start-Sleep -Milliseconds 500
Start-ScheduledTask -TaskName $task

$ok = $false
foreach ($i in 1..25) {
    try {
        $r = Invoke-WebRequest -UseBasicParsing -Uri "http://127.0.0.1:$port/index.html" -TimeoutSec 2
        if ($r.Headers['X-G7-Track'] -eq '2') { $ok = $true; break }
    } catch { }
    Start-Sleep -Milliseconds 300
}
if (-not $ok) { throw "server did not answer on port $port" }
"server: http://127.0.0.1:$port/index.html answering"

$icon = "$env:SystemRoot\System32\joy.cpl,0"
if (-not (Test-Path "$env:SystemRoot\System32\joy.cpl")) { $icon = "$pyw,0" }
$sh = New-Object -ComObject WScript.Shell
foreach ($dir in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) {
    $lnk = $sh.CreateShortcut((Join-Path $dir 'G7 Workbench.lnk'))
    $lnk.TargetPath = $pyw
    $lnk.Arguments = "`"$root\g7wb_server.py`" open index.html"
    $lnk.WorkingDirectory = $root
    $lnk.IconLocation = $icon
    $lnk.Description = 'GameSir G7 Pro workbench (configure the controller)'
    $lnk.Save()
    "shortcut: $(Join-Path $dir 'G7 Workbench.lnk')"
}
