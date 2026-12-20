@echo off
rem Build Rope Editor and run the tests.
rem
rem   build.bat            MinGW-w64 g++ (e.g. MSYS2 UCRT64 on PATH)
rem   build.bat msvc       Visual Studio C++ (found with vswhere)
rem   build.bat test       g++, tests only
rem   build.bat clean
setlocal
cd /d "%~dp0"

if /i "%~1"=="clean" (
    if exist build rmdir /s /q build
    exit /b 0
)
if /i "%~1"=="msvc" goto msvc

rem ------------------------------------------------------------------ g++
if not exist build mkdir build
set CXXFLAGS=-std=c++20 -O2 -Wall -Wextra -Wpedantic -Iinclude
set CORE=src\rope\rope.cpp src\rope\diff.cpp src\editor\buffer.cpp

echo [g++] tests
g++ %CXXFLAGS% %CORE% tests\test_main.cpp -o build\rope_tests.exe -static || exit /b 1
build\rope_tests.exe || exit /b 1
if /i "%~1"=="test" exit /b 0

echo [g++] RopeEditor.exe
windres -I src\app src\app\app.rc -O coff -o build\app_res.o || exit /b 1
g++ %CXXFLAGS% -municode -mwindows -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 ^
    %CORE% src\app\edit_view.cpp src\app\main.cpp build\app_res.o ^
    -o build\RopeEditor.exe -static -lcomctl32 -lcomdlg32 -lgdi32 -luser32 -lshell32 || exit /b 1
echo Built build\RopeEditor.exe
exit /b 0

rem ------------------------------------------------------------------ MSVC
:msvc
where cl >nul 2>nul && goto have_cl
set "VCVARS="
rem Run vswhere from its folder: "(x86)" in the path would break the for clause.
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" 2>nul && for /f "delims=" %%i in ('.\vswhere.exe -latest -products * -find VC\Auxiliary\Build\vcvars64.bat') do set "VCVARS=%%i"
popd
rem Fallback when vswhere does not know the install: the standard locations.
if not defined VCVARS for %%e in (BuildTools Community Professional Enterprise) do (
    if exist "%ProgramFiles%\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvars64.bat"
    if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2019\%%e\VC\Auxiliary\Build\vcvars64.bat"
)
if not defined VCVARS goto no_vs
call "%VCVARS%" >nul
:have_cl
where cl >nul 2>nul || (echo Visual Studio C++ tools not found.& exit /b 1)
if not exist build\msvc mkdir build\msvc
set CLFLAGS=/nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /permissive- /Iinclude /Fobuild\msvc\
set CORE=src\rope\rope.cpp src\rope\diff.cpp src\editor\buffer.cpp

echo [msvc] tests
cl %CLFLAGS% %CORE% tests\test_main.cpp /Fe:build\msvc\rope_tests.exe || exit /b 1
build\msvc\rope_tests.exe || exit /b 1

echo [msvc] RopeEditor.exe
rc /nologo /i src\app /fo build\msvc\app.res src\app\app.rc || exit /b 1
cl %CLFLAGS% /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 %CORE% src\app\edit_view.cpp src\app\main.cpp ^
    build\msvc\app.res /Fe:build\msvc\RopeEditor.exe ^
    /link /SUBSYSTEM:WINDOWS /MANIFEST:NO comctl32.lib comdlg32.lib gdi32.lib user32.lib shell32.lib || exit /b 1
echo Built build\msvc\RopeEditor.exe
exit /b 0

:no_vs
echo Visual Studio C++ tools not found.
exit /b 1
