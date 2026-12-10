@echo off
rem Starts the game and records your input from the very start (docs/INPUT_RECORDING.md).
rem Keep this file next to "Eternal Poison Recomp.exe". F9 stops recording (or just quit);
rem the recording and a copy of your saves go into the recordings folder.
cd /d "%~dp0"
start "" "Eternal Poison Recomp.exe" --record
