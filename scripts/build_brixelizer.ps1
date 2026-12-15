param(
    [string]$SdkRoot,
    [string]$BuildDirectory,
    [string]$InstallDirectory,
    [switch]$IfMissing
)

$ErrorActionPreference = 'Stop'
$repository = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$install = if ($InstallDirectory) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($InstallDirectory)
} else {
    Join-Path $repository 'engine\build\brixelizer'
}
$install = $install.TrimEnd([IO.Path]::DirectorySeparatorChar)

function Install-BrixelizerRuntime {
    $runtime = Join-Path $install 'boreal-brixelizer.dll'
    $includeDirectory = Join-Path $install 'include'
    if ($IfMissing -and
        (Test-Path -LiteralPath $runtime -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $includeDirectory 'FidelityFX\host\ffx_brixelizer.h') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $includeDirectory 'FidelityFX\gpu\brixelizer\ffx_brixelizer_trace_ops.h') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $install 'LICENSE.txt') -PathType Leaf)) {
        return
    }

    # MSBuild may inherit PSModulePath from PowerShell 7 while launching Windows PowerShell.
    Import-Module (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1')
    $version = '1.1.4'
    $sourceName = "FidelityFX-SDK-$version"
    New-Item -ItemType Directory -Force -Path $install | Out-Null

    if (!$SdkRoot) {
        $SdkRoot = Join-Path $install $sourceName
        $extracted = Join-Path $SdkRoot '.boreal-extracted'
        if (!(Test-Path -LiteralPath $extracted) -or !(Test-Path -LiteralPath (Join-Path $SdkRoot 'sdk\CMakeLists.txt'))) {
            $archive = Join-Path $install "fidelityfx-$version.zip"
            $expectedHash = '9A19E1F20BF269163F052186ED563209C5A1D0F7B1CF7E567E643DEE6CC61179'
            if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $expectedHash) {
                $download = "$archive.download"
                $ProgressPreference = 'SilentlyContinue'
                Invoke-WebRequest -UseBasicParsing "https://codeload.github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/zip/refs/tags/v$version" -OutFile $download
                if ((Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash -ne $expectedHash) {
                    throw "Unexpected FidelityFX SDK archive hash: $download"
                }
                Move-Item -LiteralPath $download -Destination $archive -Force
            }
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $zip = [IO.Compression.ZipFile]::OpenRead($archive)
            try {
                $prefix = "$sourceName/"
                foreach ($entry in $zip.Entries) {
                    if (!$entry.Name -or !$entry.FullName.StartsWith($prefix, [StringComparison]::Ordinal)) { continue }
                    $relative = $entry.FullName.Substring($prefix.Length)
                    if (!$relative.StartsWith('sdk/', [StringComparison]::Ordinal) -and
                        $relative -notin @('LICENSE.txt', 'CMakeLists.txt', 'common.cmake')) { continue }
                    $file = [IO.Path]::GetFullPath((Join-Path $SdkRoot $relative))
                    if (!$file.StartsWith("$SdkRoot\", [StringComparison]::OrdinalIgnoreCase)) {
                        throw "SDK archive entry is outside the source directory: $relative"
                    }
                    New-Item -ItemType Directory -Force -Path (Split-Path $file) | Out-Null
                    [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $file, $true)
                }
            }
            finally {
                $zip.Dispose()
            }
            Set-Content -LiteralPath $extracted -Value $version -Encoding ASCII
        }
    }

    $SdkRoot = (Resolve-Path -LiteralPath $SdkRoot).Path
    $sdk = Join-Path $SdkRoot 'sdk'
    if (!$BuildDirectory) { $BuildDirectory = Join-Path $install 'sdk-build' }
    $BuildDirectory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDirectory)

    $programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
    $vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vsArgs = @('-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64')
    $visualStudio = & $vswhere @vsArgs -property installationPath
    $visualStudioVersion = & $vswhere @vsArgs -property installationVersion
    if (!$visualStudio) { throw 'Install Visual Studio with Desktop development with C++.' }

    $generator = switch (([version]$visualStudioVersion).Major) {
        18 { 'Visual Studio 18 2026' }
        17 { 'Visual Studio 17 2022' }
        default { throw "Unsupported Visual Studio version $visualStudioVersion." }
    }
    Import-Module (Join-Path $visualStudio 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $visualStudio -SkipAutomaticLocation -DevCmdArguments '-arch=amd64 -host_arch=amd64'
    $msbuild = Join-Path $visualStudio 'MSBuild\Current\Bin\amd64\MSBuild.exe'

    & cmake -S $sdk -B $BuildDirectory -G $generator -A x64 -DFFX_API_BACKEND=DX12_X64 `
        -DFFX_ALL=OFF -DFFX_BRIXELIZER=ON -DFFX_BRIXELIZER_GI=OFF
    if ($LASTEXITCODE -ne 0) { throw 'FidelityFX SDK configuration failed.' }
    foreach ($project in @(
        'src\components\brixelizer\ffx_brixelizer_x64.vcxproj',
        'src\backends\dx12\ffx_shader_permutations_dx12.vcxproj',
        'src\backends\dx12\ffx_backend_dx12_x64.vcxproj'
    )) {
        & $msbuild (Join-Path $BuildDirectory $project) /m:1 /p:Configuration=Release /p:Platform=x64 `
            /p:BuildProjectReferences=false /p:ResolveProjectReferences=false /v:minimal /nr:false
        if ($LASTEXITCODE -ne 0) { throw "FidelityFX SDK build failed: $project" }
    }

    $exports = Join-Path $install 'brixelizer.def'
    @(
        'EXPORTS'
        'ffxGetScratchMemorySizeDX12'
        'ffxGetInterfaceDX12'
        'ffxGetDeviceDX12'
        'ffxGetResourceDX12'
        'ffxGetResourceDescriptionDX12'
        'ffxGetCommandListDX12'
        'ffxBrixelizerContextCreate'
        'ffxBrixelizerContextDestroy'
        'ffxBrixelizerGetContextInfo'
        'ffxBrixelizerBakeUpdate'
        'ffxBrixelizerUpdate'
        'ffxBrixelizerRegisterBuffers'
        'ffxBrixelizerCreateInstances'
    ) | Set-Content -LiteralPath $exports -Encoding ASCII

    $stagingDirectory = Join-Path $install 'staging'
    New-Item -ItemType Directory -Force -Path $stagingDirectory | Out-Null
    $pendingRuntime = Join-Path $stagingDirectory 'boreal-brixelizer.dll'
    & link.exe /nologo /DLL /MACHINE:X64 /INCREMENTAL:NO "/DEF:$exports" "/OUT:$pendingRuntime" `
        (Join-Path $sdk 'bin\ffx_sdk\ffx_backend_dx12_x64.lib') `
        (Join-Path $sdk 'bin\ffx_sdk\ffx_brixelizer_x64.lib') `
        (Join-Path $sdk 'libs\pix\bin\x64\WinPixEventRuntime.lib') d3d12.lib dxgi.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw 'Brixelizer runtime linking failed.' }

    New-Item -ItemType Directory -Force -Path $includeDirectory | Out-Null
    Copy-Item -LiteralPath (Join-Path $sdk 'include\FidelityFX') -Destination $includeDirectory -Recurse -Force
    Copy-Item -LiteralPath (Join-Path $SdkRoot 'LICENSE.txt') -Destination $install -Force
    if (Test-Path -LiteralPath $runtime) {
        [IO.File]::Replace($pendingRuntime, $runtime, $null)
    } else {
        [IO.File]::Move($pendingRuntime, $runtime)
    }
    Write-Host "Brixelizer runtime installed in $install. Build Showcase or Editor to stage it."
}

# The renderer and application projects can request the same shared runtime in parallel.
$hash = [System.Security.Cryptography.SHA256]::Create()
try {
    $installKey = [BitConverter]::ToString($hash.ComputeHash([Text.Encoding]::UTF8.GetBytes($install.ToUpperInvariant()))).Replace('-', '')
}
finally {
    $hash.Dispose()
}
$mutex = [System.Threading.Mutex]::new($false, "Local\BorealBrixelizer-$installKey")
try {
    try { [void]$mutex.WaitOne() }
    catch [System.Threading.AbandonedMutexException] { }
    try { Install-BrixelizerRuntime }
    finally { $mutex.ReleaseMutex() }
}
finally {
    $mutex.Dispose()
}
