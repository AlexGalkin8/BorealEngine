@call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
@cl /nologo /std:c++20 /EHsc /MDd /D_DEBUG /Iengine/include /Iengine/source/engine/source /Iengine/third_party/imgui /Iengine/include/engine/render /Iengine/source/render/source /Iengine/source/render/source/interface/d3d12 /Iengine/source/render/source/interface engine/build/checks/media-tooling-capture.cpp engine/build/checks/media-debugmenu.cpp /Fe:engine/build/checks/media-tooling-capture.exe /Fo:engine/build/checks/ /link /LIBPATH:engine/build/lib/engine/x64/Debug engine.lib engine/build/assimp/install/Debug/lib/assimp.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib shell32.lib engine/packages/WinPixEventRuntime.1.0.240308001/bin/x64/WinPixEventRuntime.lib /DEBUG:NONE /INCREMENTAL:NO
@if errorlevel 1 exit /b 1
@cd samples\BorealSample1
@C:\Projects\BorealEngine\engine\build\checks\media-tooling-capture.exe %*




















