@echo off
setlocal
pushd "%~dp0" || exit /b 1
for /f "tokens=2 delims=:" %%p in ('chcp') do set "originalCodePage=%%p"
rem CMake and Ninja must read the same localized /showIncludes prefix from MSVC.
chcp 65001 >nul
call :build %*
set "result=%errorlevel%"
chcp %originalCodePage% >nul
popd
exit /b %result%

:build
set "config=%~1"
if not defined config set "config=debug"
if "%config%"=="debug" goto configure
if "%config%"=="release" goto configure
echo Uso: build.cmd [debug^|release] [abrir]
exit /b 2

:configure
set "vsdir="
set "installer=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
set "PATH=%installer%;%PATH%"
for /f "usebackq tokens=*" %%i in (`vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vsdir=%%i"
if not defined vsdir (
    echo Instale o Visual Studio 2022 Build Tools com as ferramentas C++ x64.
    exit /b 1
)
call "%vsdir%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 || exit /b 1
set "preset=windows-%config%"
cmake --preset %preset% || exit /b 1
rem scripts/check.sh --so and CI set this to build and run only some tests. A filter that matches nothing is an error.
if defined DEEJAI_TEST_FILTER (
    cmake -DBUILD_DIR="%~dp0out\w%config:~0,1%" -P cmake\BuildForTests.cmake || exit /b 1
    echo PARCIAL: DEEJAI_TEST_FILTER esta definida, so parte dos testes vai rodar.
    ctest --preset %preset% --no-tests=error -R "%DEEJAI_TEST_FILTER%" || exit /b 1
) else (
    cmake --build --preset %preset% --parallel 4 || exit /b 1
    rem In CI, the tests left out here run in other jobs.
    if defined DEEJAI_TEST_EXCLUDE (
        echo PARCIAL: DEEJAI_TEST_EXCLUDE esta definida, so parte dos testes vai rodar.
        ctest --preset %preset% --no-tests=error -E "%DEEJAI_TEST_EXCLUDE%" || exit /b 1
    ) else (
        ctest --preset %preset% || exit /b 1
    )
)
if /i not "%~2"=="abrir" exit /b 0
set "app=out\w%config:~0,1%\app\deejai_app_artefacts\%config%\deejAi.exe"
if not exist "%app%" (
    echo Executavel nao encontrado: %app%
    exit /b 1
)
start "" "%app%" || exit /b 1
exit /b 0
