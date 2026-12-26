@echo off
rem Developers only: checks which data mods the loader lets into any online room (src\anyroom.h),
rem against tools\anyroom_cases.txt. Called by build_dll.bat (after vcvars32); fails the build on a miss.
setlocal
set ROOT=%~dp0..\
if not exist "%ROOT%build\test" mkdir "%ROOT%build\test"
pushd "%ROOT%build\test"
cl /nologo /O2 /EHsc /std:c++17 /W3 "%ROOT%tools\test_anyroom.cpp" /Fe:test_anyroom.exe >nul || (echo Any room test did not compile & popd & exit /b 1)
.\test_anyroom.exe "%ROOT%tools\anyroom_cases.txt" || (popd & exit /b 1)
popd
