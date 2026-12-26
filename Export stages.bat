@echo off
rem Writes the spawns of every map layer to mod\stages_original (one sheet per layer) and quests.csv.
rem Copy a sheet into mod\stages, edit it, then run "Build mod.bat".
call "%~dp0tools\py.bat" "%~dp0tools\build_mod.py" --export-stages
echo.
pause
