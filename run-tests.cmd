@echo off
powershell -ExecutionPolicy Bypass -File "%~dp0build.ps1" -Test
exit /b %ERRORLEVEL%
