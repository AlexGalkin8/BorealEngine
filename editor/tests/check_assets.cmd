@echo off
setlocal
pushd "%~dp0..\.." || exit /b 1
set "out=%CD%\engine\build\versioncheck"
if not exist "%out%" mkdir "%out%"
set "PATH=%CD%\editor\build\bin\x64\Release;%PATH%"
cl /nologo /std:c++20 /EHsc /MD /O1 /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX /Iengine\include /Iengine\third_party\tinygltf\source ^
  editor\tests\assetpipelinecheck.cpp /Fo"%out%\assetpipelinecheck.obj" /Fe"%out%\assetpipelinecheck.exe" ^
  /link /LTCG editor\build\obj\x64\Release\assetfiles.obj editor\build\obj\x64\Release\levelstorage.obj editor\build\obj\x64\Release\projectdescriptor.obj ^
  engine\build\lib\engine\x64\Release\engine.lib engine\build\assimp\install\release\lib\assimp.lib user32.lib ole32.lib uuid.lib shell32.lib
if errorlevel 1 goto failed
"%out%\assetpipelinecheck.exe" "%out%\pipeline-%RANDOM%-%RANDOM%"
if errorlevel 1 goto failed
popd
exit /b 0
:failed
popd
exit /b 1
