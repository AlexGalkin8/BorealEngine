@echo off
setlocal
pushd "%~dp0..\..\.." || exit /b 1
set "out=%CD%\engine\build\versioncheck\materials"
if not exist "%out%" mkdir "%out%"
set "PATH=%CD%\samples\borealshowcase\build\bin\x64\Release;%PATH%"
set "BOREAL_TEXTURE_CACHE_DIR=%out%\cache"
set "BOREAL_TEXTURE_COMPRESSION="
set "cooker=engine\build\bin\texturecooker\x64\Deploy\BorealTextureCooker.exe"
set "pbr=samples\borealshowcase\authoring\scenes\test_pbr_material\models\gltf-test-pbr-material"
cl /nologo /std:c++20 /Gy /O2 /MD /EHsc /DBOREAL_RELEASE /DBOREAL_PROFILING /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE ^
  /Iengine\include engine\tests\asset\materialassetcheck.cpp /Fo"%out%\check.obj" /Fe"%out%\check.exe" ^
  /link /LTCG engine\build\lib\engine\x64\Release\engine.lib engine\build\assimp\install\release\lib\assimp.lib user32.lib ole32.lib uuid.lib shell32.lib
if errorlevel 1 goto failed
set "run=%out%\run-%RANDOM%-%RANDOM%"
mkdir "%run%" || goto failed
set "model=%pbr%\source\gltfTest_PBRMaterial.glb"
"%cooker%" --material "%model%" "%run%\embedded" || goto failed
"%out%\check.exe" "%model%" "%run%\embedded" || goto failed
copy /Y "%pbr%\textures\check_1.png_8.png" "%run%\color.png" >nul || goto failed
(
 echo mtllib surface.mtl
 echo o Panel
 echo v 0 0 0
 echo v 1 0 0
 echo v 0 1 0
 echo usemtl Surface
 echo f 1 2 3
) > "%run%\panel.obj"
(
 echo newmtl Surface
 echo map_Kd color.png
 echo norm color.png
) > "%run%\surface.mtl"
"%cooker%" --material "%run%\panel.obj" "%run%\external" || goto failed
for %%T in ("%run%\external\*.btex") do ren "%%T" "renamed-%%~nxT" || goto failed
"%out%\check.exe" "%run%\panel.obj" "%run%\external" "%run%\color.png" || goto failed
popd
exit /b 0
:failed
popd
exit /b 1
