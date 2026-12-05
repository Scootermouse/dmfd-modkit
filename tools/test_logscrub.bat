@echo off
rem Developers only: checks that the log scrub (codemods\common\logscrub.h) keeps folder paths,
rem Windows user names and Steam account numbers out of logs, against tools\logscrub_cases.txt.
rem Called by build_dll.bat and build_codemods.bat (after vcvars32); fails the build on a miss.
setlocal
set ROOT=%~dp0..\
if not exist "%ROOT%build\test" mkdir "%ROOT%build\test"
pushd "%ROOT%build\test"
cl /nologo /O2 /EHsc /std:c++17 /W3 "%ROOT%tools\test_logscrub.cpp" /Fe:test_logscrub.exe >nul || (echo Log scrub test did not compile & popd & exit /b 1)
.\test_logscrub.exe "%ROOT%tools\logscrub_cases.txt" || (popd & exit /b 1)
popd
