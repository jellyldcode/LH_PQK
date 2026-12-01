@echo off
rem Builds tap_replay.exe next to this file from tap_replay.c and algorithm\algo.c.
rem Needs a C compiler for this computer: gcc (MinGW) on PATH, or its full path in the variable GCC.
setlocal
if not defined GCC set GCC=gcc
"%GCC%" -std=c99 -O2 -Wall -Wextra -pedantic -static -I"%~dp0..\..\algorithm" -o "%~dp0tap_replay.exe" "%~dp0tap_replay.c" "%~dp0..\..\algorithm\algo.c"
exit /b %ERRORLEVEL%
