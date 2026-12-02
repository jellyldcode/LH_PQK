@echo off
rem Builds tap_replay.exe next to this file from tap_replay.c and the sources of algorithm\.
rem Needs a C compiler for this computer: gcc (MinGW) on PATH, or its full path in the variable GCC.
setlocal
if not defined GCC set GCC=gcc
set ALGO=%~dp0..\..\algorithm
"%GCC%" -std=c99 -O2 -Wall -Wextra -pedantic -static -I"%ALGO%" -o "%~dp0tap_replay.exe" "%~dp0tap_replay.c" "%ALGO%\algo.c" "%ALGO%\algo_zone.c" "%ALGO%\algo_speed.c"
exit /b %ERRORLEVEL%
