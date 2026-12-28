@echo off
setlocal
set platform=%1
@rem doesn't use
set configuration=%2

set CPPCHECK_PARAMS=

if "%platform%" == "x64" (
	set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% -D_WIN64 -U_M_IX86 -D_M_X64
	@rem OK
) else (
	call :showhelp %0
	exit /b 1
)

if "%configuration%" == "Release" (
	set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% -U_DEBUG
	@rem OK
) else if "%configuration%" == "Debug" (
	set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% -D_DEBUG
	@rem OK
) else (
	call :showhelp %0
	exit /b 1
)

@rem Cppcheck imports property sheets but cannot evaluate MSBuild path functions.
@rem Use the same directory as src\main\msbuild\cmake.props for generated headers.
set "CMakeToolsBuildDir=%~dp0build\%platform%\CMakeTools\"
call "%~dp0tools\find-tools.bat"
if not defined CMD_CPPCHECK (
	echo cppcheck.exe was not found. so skip to run it.
	exit /b 0
)

set CPPCHECK_OUT=cppcheck-%platform%-%configuration%.xml
set CPPCHECK_LOG=cppcheck-%platform%-%configuration%.log

set CPPCHECK_PLATFORM=win64

@rem Analyzer-information cache. This is not a compiler cache: cppcheck
@rem stores one analysis result per translation unit and re-emits the
@rem cached findings, so a hit reports exactly what a miss would. It also
@rem restores the whole-program checks that -j otherwise disables.
set CPPCHECK_BUILD_DIR=%~dp0.cppcheck-build-%platform%-%configuration%
if not exist "%CPPCHECK_BUILD_DIR%" (
	mkdir "%CPPCHECK_BUILD_DIR%"
)

if exist "%CPPCHECK_OUT%" (
	del %CPPCHECK_OUT%
)

if exist "%CPPCHECK_LOG%" (
	del %CPPCHECK_LOG%
)

set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --force
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --enable=all
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --xml
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --platform=%CPPCHECK_PLATFORM%
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --output-file=%CPPCHECK_OUT%
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% -j %NUMBER_OF_PROCESSORS%
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% --project=sakura_core\sakura.vcxproj
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% "--project-configuration=%configuration%|%platform%"
set CPPCHECK_PARAMS=%CPPCHECK_PARAMS% "--cppcheck-build-dir=%CPPCHECK_BUILD_DIR%"

set ERROR_RESULT=0
if exist "%CMD_CPPCHECK%" (
	@echo "%CMD_CPPCHECK%" %CPPCHECK_PARAMS%
	"%CMD_CPPCHECK%" %CPPCHECK_PARAMS% > %CPPCHECK_LOG% || set ERROR_RESULT=1
	@echo.
	@echo The log files are %CPPCHECK_LOG% and %CPPCHECK_OUT%
	@echo cppcheck success
)
exit /b %ERROR_RESULT%


@rem ------------------------------------------------------------------------------
@rem show help
@rem see http://orangeclover.hatenablog.com/entry/20101004/1286120668
@rem ------------------------------------------------------------------------------
:showhelp
@echo off
@echo usage
@echo    %~nx1 platform configuration
@echo.
@echo parameter
@echo    platform      : x64
@echo    configuration : Release or Debug
@echo.
@echo example
@echo    %~nx1 x64   Release
@echo    %~nx1 x64   Debug
exit /b 0
