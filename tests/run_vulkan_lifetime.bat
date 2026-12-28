@echo off
rem Run from an x64 MSVC developer prompt after build_all.bat.
setlocal
set "root=%~dp0.."
set "out=%root%\obj\vk-lifetime-%RANDOM%-%RANDOM%"
set "VK_LAYER_PATH=%out%\xproc"
mkdir "%VK_LAYER_PATH%" || exit /b 1
copy /Y "%root%\dist\core\xproc_vk_layer.dll" "%VK_LAYER_PATH%\" >nul || exit /b 1
> "%VK_LAYER_PATH%\layer.json" echo {"file_format_version":"1.1.2","layer":{"name":"VK_LAYER_DGNB_xproc_bridge","type":"GLOBAL","library_path":".\\xproc_vk_layer.dll","api_version":"1.3.0","implementation_version":"1","description":"Instance lifetime test"}}
cl /nologo /EHsc /MT "%~dp0vulkan_instance_lifetime.cpp" /Fo:"%out%\lifetime.obj" /Fe:"%out%\lifetime.exe" || exit /b 1
for %%M in (0 1) do (
    > "%VK_LAYER_PATH%\xproc_mgpu.ini" echo [XPROC]
    >> "%VK_LAYER_PATH%\xproc_mgpu.ini" echo TargetExe=lifetime.exe
    >> "%VK_LAYER_PATH%\xproc_mgpu.ini" echo BlockInGameDlssG=%%M
    echo Testing BlockInGameDlssG=%%M
    "%out%\lifetime.exe" || exit /b 1
)
echo Vulkan instance lifetime test passed.
