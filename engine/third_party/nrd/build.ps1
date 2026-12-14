param(
    [string]$DxcPath,
    [string]$ArchiveDirectory,
    [ValidateRange(1, 64)][int]$Jobs = 1
)

$ErrorActionPreference = 'Stop'
$engine = (Resolve-Path "$PSScriptRoot/../..").Path
$build = Join-Path $engine 'build/nrd'
New-Item -ItemType Directory -Path $build -Force | Out-Null
if (!$ArchiveDirectory) { $ArchiveDirectory = $build }

function Get-DependencyArchive($name, $url, $sha256) {
    $archive = Join-Path $ArchiveDirectory "$name.zip"
    if (!(Test-Path -LiteralPath $archive)) { Invoke-WebRequest -Uri $url -OutFile $archive }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $sha256) {
        throw "Unexpected SHA-256 for $archive"
    }
    return $archive
}

function Expand-Dependency($name, $directory, $url, $sha256) {
    $archive = Get-DependencyArchive $name $url $sha256
    $destination = Join-Path $build $directory
    if (!(Test-Path -LiteralPath "$destination/CMakeLists.txt")) {
        Expand-Archive -LiteralPath $archive -DestinationPath $build -Force
    }
    return $destination
}

$nrd = Expand-Dependency 'nrd-v4.18.0' 'NRD-4.18.0' 'https://codeload.github.com/NVIDIA-RTX/NRD/zip/refs/tags/v4.18.0' 'D9CB9476C11A8773BFE32D99D26E7038BAC0EF3E09957F63E35C3B0FE9F29790'
$shaderMake = Expand-Dependency 'shadermake' 'ShaderMake-3f01623a76b092ac127d2debd79a672f55d77665' 'https://codeload.github.com/NVIDIA-RTX/ShaderMake/zip/3f01623a76b092ac127d2debd79a672f55d77665' 'BECDD4593F09F42B191C3A9579569D6497869AD624FDB0275F7708508BFCADD7'
$mathLib = Expand-Dependency 'mathlib-v11' 'MathLib-11' 'https://codeload.github.com/NVIDIA-RTX/MathLib/zip/refs/tags/v11' '33058C0F4452FD69DADAD43E309ACD276C9570A4C01DCB55A89C2CE54837CBAB'

if (!$DxcPath) {
    $archive = Get-DependencyArchive 'dxc-v1.9.2609' 'https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2609/dxc_2026_09_29.zip' 'AD31B1FC8443175D204F77A611FDB3EF2EC42759BDC2F1167368DE24A4A7E7F1'
    $compiler = Join-Path $build 'dxc-v1.9.2609'
    $DxcPath = Join-Path $compiler 'bin/x64/dxc.exe'
    if (!(Test-Path -LiteralPath $DxcPath)) {
        Expand-Archive -LiteralPath $archive -DestinationPath $compiler -Force
    }
}
$DxcPath = (Resolve-Path -LiteralPath $DxcPath).Path
$vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild/Current/Bin/amd64/MSBuild.exe'
if (!$msbuild) { throw 'Visual Studio C++ x64 tools are required.' }

& cmake -S $nrd -B "$build/dxil" -G 'Visual Studio 18 2026' -A x64 `
    "-DFETCHCONTENT_SOURCE_DIR_SHADERMAKE=$shaderMake" "-DFETCHCONTENT_SOURCE_DIR_MATHLIB=$mathLib" `
    "-DSHADERMAKE_DXC_PATH=$DxcPath" -DSHADERMAKE_FIND_COMPILERS=OFF -DSHADERMAKE_TOOL=OFF `
    -DCMAKE_SUPPRESS_REGENERATION=ON `
    -DNRD_EMBEDS_DXIL_SHADERS=ON -DNRD_EMBEDS_DXBC_SHADERS=OFF -DNRD_EMBEDS_SPIRV_SHADERS=OFF `
    -DNRD_NORMAL_ENCODING=2 -DNRD_ROUGHNESS_ENCODING=1
if ($LASTEXITCODE -ne 0) { throw "NRD configuration failed with code $LASTEXITCODE" }

& $msbuild "$build/dxil/NRD.vcxproj" "/m:$Jobs" /p:Configuration=Release /p:Platform=x64 /nologo /verbosity:minimal
if ($LASTEXITCODE -ne 0) { throw "NRD build failed with code $LASTEXITCODE" }
