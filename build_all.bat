@echo off
setlocal EnableExtensions

pushd "%~dp0" >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Failed to switch to project directory: "%~dp0"
    exit /b 1
)

set "BUILD_MODE=all"
if /i "%~1"=="core" (
    set "BUILD_MODE=core"
) else if not "%~1"=="" (
    echo [ERROR] Unknown argument: "%~1"
    echo Usage: build_all.bat [core]
    popd >nul 2>&1
    exit /b 1
)

echo ============================================================================
echo  DualGPU-NeuralBridge Build Script ^(mode: %BUILD_MODE%^)
echo ============================================================================

REM ----------------------------------------------------------------------------
REM 1. Locate and initialize MSVC x64 toolchain (vcvars64.bat)
REM ----------------------------------------------------------------------------
set "VCVARS="

set "DEFAULT_VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if exist "%DEFAULT_VCVARS%" (
    set "VCVARS=%DEFAULT_VCVARS%"
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VCVARS (
    if exist "%VSWHERE%" (
        for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do (
            if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" (
                set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
            )
        )
    )
)

if not defined VCVARS (
    for %%R in (
        "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\18\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\18\Community"
        "C:\Program Files\Microsoft Visual Studio\18\Professional"
        "C:\Program Files\Microsoft Visual Studio\18\Enterprise"
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools"
        "C:\Program Files\Microsoft Visual Studio\2022\Community"
        "C:\Program Files\Microsoft Visual Studio\2022\Professional"
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise"
    ) do (
        if not defined VCVARS (
            if exist "%%~R\VC\Auxiliary\Build\vcvars64.bat" (
                set "VCVARS=%%~R\VC\Auxiliary\Build\vcvars64.bat"
            )
        )
    )
)

if not defined VCVARS (
    echo [ERROR] Could not locate vcvars64.bat for Visual Studio BuildTools / VS x64.
    popd >nul 2>&1
    exit /b 1
)

echo [INFO] Initializing VS x64 environment: "%VCVARS%"
call "%VCVARS%" >nul
if errorlevel 1 (
    echo [ERROR] Failed to initialize VS x64 environment from "%VCVARS%".
    popd >nul 2>&1
    exit /b 1
)

REM ----------------------------------------------------------------------------
REM 2. Ensure output directories exist
REM ----------------------------------------------------------------------------
if not exist "obj" mkdir "obj"
if errorlevel 1 (
    echo [ERROR] Failed to create obj\ directory.
    popd >nul 2>&1
    exit /b 1
)
if not exist "dist" mkdir "dist"
if not exist "dist\core" mkdir "dist\core"
if errorlevel 1 (
    echo [ERROR] Failed to create dist\ subdirectories.
    popd >nul 2>&1
    exit /b 1
)

REM ----------------------------------------------------------------------------
REM 3. Build Core Components (XInput proxy, Version proxy, Worker, Vulkan layer)
REM ----------------------------------------------------------------------------
echo [1/6] Assembling src\core\xinput_tramp.asm ...
ml64 /nologo /c /Foobj\xinput_tramp.obj src\core\xinput_tramp.asm
if errorlevel 1 (
    echo [ERROR] ml64 failed assembling src\core\xinput_tramp.asm.
    popd >nul 2>&1
    exit /b 1
)

echo [2/6] Building dist\core\xproc_proxy_xinput.dll ...
cl /nologo /O2 /EHsc /MT /LD /DXPROC_BUILD_XINPUT_PROXY src\core\xproc_producer.cpp obj\xinput_tramp.obj /Fe:dist\core\xproc_proxy_xinput.dll /Fo:obj\xproc_proxy_xinput.obj /link /DEF:src\core\xinput1_4.def /IMPLIB:obj\xproc_proxy_xinput.lib
if errorlevel 1 (
    echo [ERROR] Failed to build dist\core\xproc_proxy_xinput.dll.
    popd >nul 2>&1
    exit /b 1
)

echo [3/6] Assembling src\core\version_tramp.asm ...
ml64 /nologo /c /Foobj\version_tramp.obj src\core\version_tramp.asm
if errorlevel 1 (
    echo [ERROR] ml64 failed assembling src\core\version_tramp.asm.
    popd >nul 2>&1
    exit /b 1
)

echo [4/6] Building dist\core\xproc_proxy_version.dll ...
cl /nologo /O2 /EHsc /MT /LD /DXPROC_BUILD_VERSION_PROXY src\core\xproc_producer.cpp obj\version_tramp.obj /Fe:dist\core\xproc_proxy_version.dll /Fo:obj\xproc_proxy_version.obj /link /DEF:src\core\version.def /IMPLIB:obj\xproc_proxy_version.lib
if errorlevel 1 (
    echo [ERROR] Failed to build dist\core\xproc_proxy_version.dll.
    popd >nul 2>&1
    exit /b 1
)

echo [5/6] Building dist\core\nvngx.dll_xproc_worker.exe ...
cl /nologo /O2 /EHsc /MT src\core\xproc_worker.cpp /Fe:dist\core\nvngx.dll_xproc_worker.exe /Fo:obj\xproc_worker.obj /link /SUBSYSTEM:WINDOWS
if errorlevel 1 (
    echo [ERROR] Failed to build dist\core\nvngx.dll_xproc_worker.exe.
    popd >nul 2>&1
    exit /b 1
)

echo [6/6] Building dist\core\xproc_vk_layer.dll ...
cl /nologo /O2 /EHsc /MT /LD src\core\xproc_vk_layer.cpp /Fe:dist\core\xproc_vk_layer.dll /Fo:obj\xproc_vk_layer.obj /link /DEF:src\core\xproc_vk_layer.def /IMPLIB:obj\xproc_vk_layer.lib d3d12.lib dxgi.lib user32.lib winmm.lib
if errorlevel 1 (
    echo [ERROR] Failed to build dist\core\xproc_vk_layer.dll.
    popd >nul 2>&1
    exit /b 1
)

if exist "THIRD_PARTY_NOTICES.txt" (
    copy /Y "THIRD_PARTY_NOTICES.txt" "dist\THIRD_PARTY_NOTICES.txt" >nul
)
if exist "LICENSE" (
    copy /Y "LICENSE" "dist\LICENSE" >nul
)

if /i "%BUILD_MODE%"=="core" (
    echo ============================================================================
    echo  Core build succeeded!
    echo ============================================================================
    popd >nul 2>&1
    exit /b 0
)

REM ----------------------------------------------------------------------------
REM 4. Build Desktop Dashboard App (src\app\)
REM ----------------------------------------------------------------------------
if not exist "src\app\app.rc" (
    echo [ERROR] Missing src\app\app.rc for full build.
    popd >nul 2>&1
    exit /b 1
)
if not exist "src\app\main.cpp" (
    echo [ERROR] Missing src\app\main.cpp for full build.
    popd >nul 2>&1
    exit /b 1
)

echo [7/8] Compiling resources src\app\app.rc ...
rc /nologo /fo obj\app.res src\app\app.rc
if errorlevel 1 (
    echo [ERROR] rc failed compiling src\app\app.rc.
    popd >nul 2>&1
    exit /b 1
)

echo [8/8] Building dist\DualGPU-Bridge.exe ...
cl /nologo /O2 /EHsc /MT /Ithird_party\webview2 src\app\main.cpp obj\app.res third_party\webview2\WebView2LoaderStatic.lib /Fe:dist\DualGPU-Bridge.exe /Fo:obj\app_main.obj /link /SUBSYSTEM:WINDOWS dxgi.lib d3d12.lib dwmapi.lib ole32.lib oleaut32.lib shell32.lib comdlg32.lib advapi32.lib user32.lib shlwapi.lib gdi32.lib uuid.lib
if errorlevel 1 (
    echo [ERROR] Failed to build dist\DualGPU-Bridge.exe.
    popd >nul 2>&1
    exit /b 1
)

echo ============================================================================
echo  Full build succeeded! Output is in dist\
echo ============================================================================
popd >nul 2>&1
exit /b 0
