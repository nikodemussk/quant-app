@echo off
rem Starts the desk without changing the PC's PowerShell policy: Bypass applies to this one process only.
rem Arguments pass through, e.g.  run_desk.cmd -Day 20191230 -Speed 10
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0run_desk.ps1" %*
