@echo off
setlocal
pushd "%~dp0..\..\.." || exit /b 1
set "out=%CD%\engine\build\versioncheck\scenes"
if not exist "%out%" mkdir "%out%"
set "PATH=%CD%\engine\build\bin\texturecooker\x64\Deploy;%PATH%"
set "BOREAL_TEXTURE_CACHE_DIR=%out%\cache"
set "BOREAL_TEXTURE_COMPRESSION="
set "run=%out%\run-%RANDOM%-%RANDOM%"
mkdir "%run%" || goto failed
cl /nologo /std:c++20 /Gy /O2 /MD /EHsc /DBOREAL_DEPLOY /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE ^
  /Iengine\include engine\tests\asset\sceneassetcheck.cpp /Fo"%out%\check.obj" /Fe"%out%\check.exe" ^
  /link /LTCG engine\build\lib\engine\x64\Deploy\engine.lib engine\build\assimp\install\release\lib\assimp.lib user32.lib ole32.lib uuid.lib shell32.lib
if errorlevel 1 goto failed
BorealTextureCooker.exe --scene samples\borealshowcase\authoring test_pbr_material "%run%" || goto failed
set "BOREAL_MESH_LOD_CACHE_DIR=%run%\unexpected-runtime-lods"
pushd "%run%" || goto failed
"%out%\check.exe" "%run%" test_pbr_material
set "rc=%errorlevel%"
if exist "%BOREAL_MESH_LOD_CACHE_DIR%" set "rc=1"
popd
popd
exit /b %rc%
:failed
popd
exit /b 1
