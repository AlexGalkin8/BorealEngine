@echo off
setlocal
pushd "%~dp0..\..\.." || exit /b 1
set "out=%CD%\engine\build\versioncheck\basset"
if not exist "%out%" mkdir "%out%"
set "PATH=%CD%\samples\borealshowcase\build\bin\x64\Release;%PATH%"
set "BOREAL_TEXTURE_CACHE_DIR=%out%\cache"
set "BOREAL_TEXTURE_COMPRESSION="
set "cooker=engine\build\bin\texturecooker\x64\Deploy\BorealTextureCooker.exe"
set "source=samples\borealshowcase\authoring\scenes\test_pbr_material\models\gltf-test-pbr-material\textures\check_1.png_8.png"
cl /nologo /std:c++20 /Gy /O2 /MD /EHsc /DBOREAL_RELEASE /DBOREAL_PROFILING /DUSE_DEBUG_NAMES /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE ^
  /Iengine\include /Iengine\include\engine\render /Iengine\source\render\source /Iengine\source\render\source\passes ^
  /Iengine\source\render\source\interface\d3d12 /Iengine\third_party\imgui /Iengine\third_party\implot /Iengine\build\nrd\NRD-4.18.0\Include ^
  engine\tests\asset\textureassetcheck.cpp /Fo"%out%\textureassetcheck.obj" /Fe"%out%\textureassetcheck.exe" ^
  /link /LTCG engine\build\lib\engine\x64\Release\engine.lib engine\build\rmlui\lib\Release\rmlui.lib engine\build\rmlui\lib\Release\freetype.lib ^
  engine\build\assimp\install\release\lib\assimp.lib engine\packages\WinPixEventRuntime.1.0.240308001\bin\x64\WinPixEventRuntime.lib ^
  d3d12.lib dxgi.lib dxguid.lib user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib oleaut32.lib uuid.lib delayimp.lib /DELAYLOAD:d3d12.dll
if errorlevel 1 goto failed
"%cooker%" --texture "%source%" "%out%\textures\checker.btex"
if errorlevel 1 goto failed
"%out%\textureassetcheck.exe" "%source%" "%out%\textures\checker.btex"
if errorlevel 1 goto failed
set "model=samples\borealshowcase\authoring\scenes\cornell_box_spheres\models\cornell_box_spheres.glb"
"%cooker%" --mesh "%model%" "%out%\meshes"
if errorlevel 1 goto failed
"%out%\textureassetcheck.exe" --mesh "%model%" "%out%\meshes"
if errorlevel 1 goto failed
if not "%~1"=="" (
  "%out%\textureassetcheck.exe" --package "%~1" "samples\borealshowcase\data"
  if errorlevel 1 goto failed
)
popd
exit /b 0
:failed
popd
exit /b 1
