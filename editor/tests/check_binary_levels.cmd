@echo off
setlocal
pushd "%~dp0..\.." || exit /b 1
set "out=%CD%\engine\build\versioncheck\binary-level-%RANDOM%-%RANDOM%"
mkdir "%out%" || exit /b 1
set "PATH=%CD%\engine\build\bin\texturecooker\x64\Deploy;%PATH%"
BorealTextureCooker.exe --stage-products samples\borealshowcase\data "%out%\data" test_pbr_material || goto failed
BorealTextureCooker.exe --stage-products samples\borealterrain\data "%out%\terrain" terrain_test || goto failed
cl /nologo /std:c++20 /EHsc /MD /O1 /Gy /DNDEBUG /DUNICODE /D_UNICODE /DBOREAL_RELEASE /DBOREAL_PROFILING /DNOMINMAX ^
 /Iengine\include /Iengine\third_party\imgui /Iengine\third_party\tinygltf\source editor\tests\binarylevelcheck.cpp /Fo"%out%\test.obj" /Fe"%out%\test.exe" ^
 /link /LTCG editor\build\obj\x64\Release\modelimport.obj editor\build\obj\x64\Release\materialcooker.obj editor\build\obj\x64\Release\assetpreview.obj editor\build\obj\x64\Release\assetfiles.obj editor\build\obj\x64\Release\levelstorage.obj engine\build\lib\engine\x64\Release\engine.lib ^
 engine\build\assimp\install\release\lib\assimp.lib user32.lib ole32.lib uuid.lib shell32.lib
if errorlevel 1 goto failed
"%out%\test.exe" "%out%\data" "%out%\terrain" || goto failed
BorealTextureCooker.exe --stage-products "%out%\data" "%out%\selected" new_level street_a street_b || goto failed
BorealTextureCooker.exe --pack "%out%\selected" "%out%\content.pak" || goto failed
BorealTextureCooker.exe --verify-package "%out%" new_level street_a street_b || goto failed
popd
exit /b 0
:failed
popd
exit /b 1
