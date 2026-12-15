@echo off
setlocal
pushd "%~dp0"
if not exist "memgov-studio.exe" (
  if not exist "..\.build\studio\memgov-studio.exe" (
    echo Build Studio with scripts\build-host.ps1 first, or extract the full Studio ZIP.
    pause
    popd
    exit /b 1
  )
  cd ..
  set "MANGO_STUDIO=.build\studio\memgov-studio.exe"
) else (
  set "MANGO_STUDIO=memgov-studio.exe"
)
echo MANGO Studio - QNX test dashboard
echo Use a dedicated idle QNX target with the demo programs installed.
echo Run and Compare start workloads on the target. Stop them before closing this window.
powershell.exe -NoProfile -Command "$target=(Read-Host 'QNX IP or SSH alias (blank to exit)').Trim(); if (!$target) { exit 0 }; if ($target -notmatch '^[a-zA-Z0-9][a-zA-Z0-9._-]*$') { throw 'Use an IPv4 address or SSH alias' }; $port=(Read-Host 'SSH port (blank for SSH config or 22)').Trim(); if (!$port) { $port='22' }; if ($port -notmatch '^[1-9][0-9]{0,4}$' -or [int]$port -gt 65535) { throw 'Invalid port' }; $studio=Join-Path (Get-Location) $env:MANGO_STUDIO; & $studio live --host $target --port $port --no-optimizer --open; exit $LASTEXITCODE"
if errorlevel 1 pause
popd
endlocal
