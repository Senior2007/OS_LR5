@echo off
setlocal
set "LAB5_TESTS=%~dp0"
set "LAB5_BIN=%~1"
set "LAB5_OUTPUT=%~2"
set "LAB5_CLIENTS=%~3"
set "LAB5_COUNT=%~4"
set "LAB5_REPEATS=%~5"
set "LAB5_MODE=%~6"
set "LAB5_PORT=%~7"
powershell.exe -NoLogo -NoProfile -Command "$ErrorActionPreference='Stop'; Add-Type -Path (Join-Path $env:LAB5_TESTS 'ChatTests.cs'); [ChatTests]::Run($env:LAB5_TESTS, $env:LAB5_BIN, $env:LAB5_OUTPUT, $env:LAB5_CLIENTS, $env:LAB5_COUNT, $env:LAB5_REPEATS, $env:LAB5_MODE, $env:LAB5_PORT)"
exit /b %errorlevel%
