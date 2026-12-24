param(
    [string]$RuntimeDirectory = "$PSScriptRoot/../../../samples/borealshowcase/build/bin/x64/Release",
    [string]$ArchiveDirectory,
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
$engine = (Resolve-Path "$PSScriptRoot/../..").Path
$build = Join-Path $engine 'build/radeonrays'
New-Item -ItemType Directory -Path $build -Force | Out-Null
if (!$ArchiveDirectory) { $ArchiveDirectory = $build }

function Expand-Dependency($name, $url, $sha256) {
    $archive = Join-Path $ArchiveDirectory "$name.zip"
    if (!(Test-Path -LiteralPath $archive)) {
        $temporary = "$archive.$PID.tmp"
        try {
            Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $temporary
            if ((Get-FileHash -LiteralPath $temporary -Algorithm SHA256).Hash -ne $sha256) {
                throw "Unexpected SHA-256 for $name"
            }
            Move-Item -LiteralPath $temporary -Destination $archive
        } finally {
            if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
        }
    }
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $sha256) {
        throw "Unexpected SHA-256 for $archive"
    }
    Expand-Archive -LiteralPath $archive -DestinationPath $build -Force
}

Expand-Dependency 'radeonrays-4.1' 'https://codeload.github.com/GPUOpen-LibrariesAndSDKs/RadeonRays_SDK/zip/refs/tags/4.1' 'C91474CA5F83CC97DAEE0826FBF59108B429708CBD083CE90DA5C0175BB06D0F'
Expand-Dependency 'spdlog-1.15.3' 'https://codeload.github.com/gabime/spdlog/zip/refs/tags/v1.15.3' 'B74274C32C8BE5DBA70B7006C1D41B7D3E5FF0DFF8390C8B6390C1189424E094'

$sdk = Join-Path $build 'RadeonRays_SDK-4.1'
$core = Join-Path $sdk 'src/core'
$source = Join-Path $core 'src'
& "$PSScriptRoot/patch_kernels.ps1" -KernelDirectory (Join-Path $source 'dx/kernels')
& "$PSScriptRoot/patch_scenes.ps1" -SourceDirectory $source
$api = Join-Path $source 'radeonrays.cpp'
$cpp = [IO.File]::ReadAllText($api).Replace('Info("rrSetLogLevel({})", log_level)', 'Info("rrSetLogLevel({})", static_cast<int>(log_level))')
[IO.File]::WriteAllText($api, $cpp)

$compiler = Join-Path $source 'dx/shader_compiler.cpp'
$cpp = [IO.File]::ReadAllText($compiler).Replace('#include <atomic>', "#include <atomic>$([Environment]::NewLine)#include <filesystem>")
$modulePath = @'
namespace
{
const int kModuleAnchor = 0;

std::wstring KernelPath(const std::string& upstream)
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&kModuleAnchor), &module))
    {
        return {};
    }
    wchar_t path[32768];
    const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path))
    {
        return {};
    }
    const auto kernel = std::filesystem::path(upstream).filename();
    return (std::filesystem::path(path).parent_path() / L"radeonrays-kernels" / kernel).wstring();
}
}

namespace rt::dx
'@
$cpp = [regex]::Replace($cpp, '(?m)^namespace rt::dx\r?$', { param($match) $modulePath })
$cpp = $cpp.Replace('StringToWideString(file_name).c_str()', 'KernelPath(file_name).c_str()')
[IO.File]::WriteAllText($compiler, $cpp)

if (!(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'Visual Studio C++ x64 tools are required.' }
    & "$vs/Common7/Tools/Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
}

$files = @("$source/radeonrays.cpp", "$source/utils/logger.cpp") +
    @(Get-ChildItem "$source/dx", "$source/dx/algorithm" -File -Filter '*.cpp' | ForEach-Object FullName)
$flags = @('/nologo', '/utf-8', '/std:c++17', '/EHsc', '/O2', '/MD', '/MP4', '/LD', '/DNDEBUG', '/DRR_EXPORT_API', '/DRR_ENABLE_DX12')
$flags += "/I$core/include", "/I$source", "/I$core", "/I$build/spdlog-1.15.3/include"
Push-Location $build
try {
    & cl.exe @flags @files /Feboreal-radeonrays.dll /link d3d12.lib dxgi.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw "Radeon Rays compiler failed with code $LASTEXITCODE" }
} finally {
    Pop-Location
}
if ($BuildOnly) { return }

New-Item -ItemType Directory -Path $RuntimeDirectory -Force | Out-Null
$RuntimeDirectory = (Resolve-Path $RuntimeDirectory).Path
Copy-Item -LiteralPath "$build/boreal-radeonrays.dll" -Destination $RuntimeDirectory -Force
$kernels = Join-Path $RuntimeDirectory 'radeonrays-kernels'
New-Item -ItemType Directory -Path $kernels -Force | Out-Null
Copy-Item -Path "$source/dx/kernels/*" -Destination $kernels -Recurse -Force
Copy-Item -Path "$source/dx/algorithm/kernels/*" -Destination $kernels -Recurse -Force
Copy-Item -LiteralPath "$sdk/LICENSE" -Destination "$RuntimeDirectory/radeonrays-license.txt" -Force
Copy-Item -LiteralPath "$build/spdlog-1.15.3/LICENSE" -Destination "$RuntimeDirectory/radeonrays-spdlog-license.txt" -Force
