param(
    [ValidateSet('Debug', 'Release', 'All')]
    [string]$Configuration = 'All'
)

$ErrorActionPreference = 'Stop'
$engineRoot = Join-Path $PSScriptRoot '..\engine'
$work = Join-Path $engineRoot 'build\assimp'
$source = Join-Path $engineRoot 'third_party\assimp\source'
$build = Join-Path $work 'ninja-x64'
if (!(Test-Path -LiteralPath (Join-Path $source 'CMakeLists.txt'))) {
    throw 'Initialize Assimp with git submodule update --init -- engine/third_party/assimp/source.'
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$installation) { throw 'Install Visual Studio with the Desktop development with C++ workload.' }
$ninja = Join-Path $installation 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
if (!(Test-Path -LiteralPath $ninja)) { throw 'Install C++ CMake tools for Windows in Visual Studio Installer.' }

Import-Module (Join-Path $installation 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $installation -SkipAutomaticLocation -DevCmdArguments '-arch=amd64 -host_arch=amd64'

cmake -S $source -B $build -G "Ninja Multi-Config" "-DCMAKE_MAKE_PROGRAM=$ninja" `
    -DASSIMP_BUILD_TESTS=OFF -DASSIMP_BUILD_ASSIMP_TOOLS=OFF -DASSIMP_BUILD_SAMPLES=OFF `
    -DASSIMP_NO_EXPORT=ON -DASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT=OFF `
    -DASSIMP_BUILD_OBJ_IMPORTER=ON -DASSIMP_BUILD_FBX_IMPORTER=ON -DASSIMP_BUILD_GLTF_IMPORTER=ON `
    -DASSIMP_BUILD_ZLIB=ON -DASSIMP_BUILD_DRACO=OFF -DASSIMP_WARNINGS_AS_ERRORS=OFF `
    -DCMAKE_POLICY_DEFAULT_CMP0141=NEW -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=ProgramDatabase `
    -DBUILD_SHARED_LIBS=ON '-DLIBRARY_SUFFIX:STRING=' -DASSIMP_INJECT_DEBUG_POSTFIX=OFF '-DCMAKE_DEBUG_POSTFIX='
if ($LASTEXITCODE -ne 0) { throw 'Assimp configuration failed.' }

$configurations = if ($Configuration -eq 'All') { @('Debug', 'Release') } else { @($Configuration) }
foreach ($config in $configurations) {
    cmake --build $build --config $config --parallel 4
    if ($LASTEXITCODE -ne 0) { throw "Assimp $config build failed." }

    cmake --install $build --config $config --prefix (Join-Path $work "install\$config")
    if ($LASTEXITCODE -ne 0) { throw "Assimp $config installation failed." }
}
