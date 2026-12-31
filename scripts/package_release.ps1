# Package the stock Windows Editor and the two-level Showcase from completed builds.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Destination,
    [switch]$Release
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (Test-Path -LiteralPath $Destination) { throw "Use a new archive directory. $Destination already exists." }
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$root = (Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$engine = Join-Path $root 'engine'
$editor = Join-Path $root 'editor/build/bin/x64/Release'
$game = Join-Path $root 'samples/borealshowcase/build/bin/x64/Deploy'
$version = Get-Content -LiteralPath "$engine/version.json" -Raw | ConvertFrom-Json
$product = "$($version.major).$($version.minor).$($version.patch)"
$revision = git.exe -C $root rev-parse --verify HEAD
if ($LASTEXITCODE -ne 0 -or $revision -notmatch '^[0-9a-f]{40,64}$') { throw 'Cannot identify the source revision.' }
$shallow = git.exe -C $root rev-parse --is-shallow-repository
if ($LASTEXITCODE -ne 0 -or $shallow -ne 'false') { throw 'Use a full checkout to verify the build number.' }
$number = git.exe -C $root rev-list --count $revision
if ($LASTEXITCODE -ne 0 -or $number -notmatch '^[0-9]+$') { throw 'Cannot identify the build number.' }
$fileVersion = "$product.$number"
if ($version.prerelease) { $product += "-$($version.prerelease)" }
if ($product -notmatch '^\d+\.\d+\.\d+(-[a-zA-Z0-9.-]+)?$') { throw 'Invalid product version.' }

$label = "$product-preview.$number"
if ($Release) {
    if ($version.prerelease) { throw 'A final package requires an empty prerelease identifier.' }
    $status = git.exe -C $root status --porcelain --untracked-files=normal
    if ($LASTEXITCODE -ne 0 -or $status) { throw 'A final package requires a clean working tree.' }
    $label = $product
}

function Assert-Executable([string]$Directory, [string]$Name, [string]$Configuration) {
    $info = (Get-Item -LiteralPath "$Directory/$Name").VersionInfo
    $expected = "Boreal Engine $product | Build $number | $Configuration x64 | Git $revision"
    if ($info.OriginalFilename -cne $Name -or $info.ProductVersion -cne $product -or
        $info.FileVersion -cne $fileVersion -or $info.Comments -cne $expected) {
        throw "$Name does not match '$expected'. Rebuild $Configuration x64."
    }
}

function Add-ProductFile([hashtable]$Files, [string]$Directory, [string]$Name, [string]$Entry = $Name) {
    $source = Get-Item -LiteralPath (Join-Path $Directory $Name) -Force
    if ($source.PSIsContainer -or !$source.Length -or ($source.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected a non-empty file at $($source.FullName)."
    }
    if ($Entry -match '(^/|\\|:|(^|/)\.\.(/|$))' -or $Files.ContainsKey($Entry)) { throw "Invalid or duplicate archive path $Entry." }
    $Files[$Entry] = $source.FullName
}

function Assert-StagedFile([string]$Path, [string]$Source) {
    $expected = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -cne $expected) {
        throw "Expected a stock copy of $Source at $Path. Rebuild the application before packaging."
    }
}

function Add-EditorShaders([hashtable]$Files) {
    # Use the solution as the allowlist. Local shader experiments may live in the same folders.
    [xml]$solution = Get-Content -LiteralPath "$engine/BorealEngine.slnx" -Raw
    foreach ($attribute in $solution.SelectNodes("//*[local-name()='File']/@Path")) {
        $path = $attribute.Value.Replace('\', '/')
        if ($path -match '^shaders/.+\.hlsli?$') { Add-ProductFile $Files $engine $path }
    }
    $tracked = git.exe -C $engine ls-files -- shaders
    if ($LASTEXITCODE -ne 0 -or !$tracked) { throw 'Cannot verify the Editor shader list.' }
    foreach ($path in $tracked) {
        if ($path -match '\.hlsli?$' -and !$Files.ContainsKey($path)) {
            throw "Add $path to BorealEngine.slnx before packaging the Editor."
        }
    }
}

function Add-HeaderNotice([hashtable]$Files, [string]$Name, [string]$Source, [string]$Pattern = '(?s)^\s*/\*.*?\*/') {
    $content = [IO.File]::ReadAllText("$engine/$Source")
    $notice = [regex]::Match($content, $Pattern).Value
    if ($notice -notmatch 'Copyright' -or $notice -notmatch 'permission|redistribution and use' -or $notice -notmatch 'WARRANT') {
        throw "Check the notice in $Source."
    }
    $Files.Add("licenses/$Name.txt", [Text.Encoding]::UTF8.GetBytes($notice.Trim() + "`r`n"))
}

Assert-Executable $editor 'Editor.exe' 'Release'
Assert-Executable $game 'BorealShowcase.exe' 'Deploy'
$cooker = "$engine/build/bin/texturecooker/x64/Deploy"
Assert-Executable $cooker 'BorealTextureCooker.exe' 'Deploy'

# Reject stale profiles, local overrides and custom Deploy level selections.
foreach ($name in 'settings.json','input.json') {
    Assert-StagedFile "$editor/config/$name" "$root/editor/config/$name"
}
Assert-StagedFile "$game/config/settings.json" "$root/samples/borealshowcase/config/motion_vectors_settings.json"
Assert-StagedFile "$game/config/input.json" "$root/samples/borealshowcase/config/input.json"
Assert-StagedFile "$game/third-party-notices.md" "$root/samples/borealshowcase/deploy/third-party-notices.md"
if ((Get-Content -LiteralPath "$game/data/.pak-required" -Raw) -cne 'BPAK') { throw 'Expected a packaged Showcase.' }
# The stock preview must also open on machines without a developer's external key.
function Assert-StandalonePackage([string]$Directory) {
    $previous = $env:BOREAL_PAK_KEY_FILE
    try {
        $env:BOREAL_PAK_KEY_FILE = $null
        & "$cooker/BorealTextureCooker.exe" --verify-package-products $Directory `
            "$root/samples/borealshowcase/data" --environment "$root/samples/borealshowcase/deploy/environment.json" `
            motion_vectors test_pbr_material
        if ($LASTEXITCODE) { throw 'Expected a standalone content.pak matching both stock levels and their native products.' }
    }
    finally { $env:BOREAL_PAK_KEY_FILE = $previous }
}
Assert-StandalonePackage "$game/data"

# Evaluate the same runtime inputs as the applications, without running any build targets.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -or !$installation) { throw 'MSBuild with the C++ toolchain is required to verify runtime files.' }
$msbuild = Join-Path $installation 'MSBuild/Current/Bin/amd64/MSBuild.exe'

function Get-RuntimeFiles([string]$Project, [string]$Configuration) {
    $result = [IO.Path]::GetTempFileName()
    try {
        $names = 'WindowsSdkDir,TargetPlatformVersion,BorealNrdRoot,BorealNrdRuntime,BorealAssimpRoot,BorealRadeonRaysRuntime,WinPixEventRuntimeRoot'
        & $msbuild $Project -nologo -noAutoResponse -nr:false -clp:ErrorsOnly "-p:Configuration=$Configuration" -p:Platform=x64 `
            "-getProperty:$names" '-getItem:RadeonRaysKernel,_RrLicenses' "-getResultOutputFile:$result" | Out-Host
        if ($LASTEXITCODE) { throw "Cannot evaluate runtime files for $Project." }
        $inputs = [IO.File]::ReadAllText($result) | ConvertFrom-Json
    }
    finally { [IO.File]::Delete($result) }

    $p = $inputs.Properties
    $sdk = Join-Path $p.WindowsSdkDir "bin/$($p.TargetPlatformVersion)/x64"
    $licenses = $inputs.Items._RrLicenses
    if ($licenses.Count -ne 2 -or !$inputs.Items.RadeonRaysKernel.Count) {
        throw "Expected Radeon Rays runtime inputs in $Project."
    }
    $files = @{
        'dxcompiler.dll' = "$sdk/dxcompiler.dll"
        'dxil.dll' = "$sdk/dxil.dll"
        'assimp.dll' = "$($p.BorealAssimpRoot)/bin/assimp.dll"
        'NRD.dll' = $p.BorealNrdRuntime
        'licenses/NRD-LICENSE.txt' = "$($p.BorealNrdRoot)/LICENSE.txt"
        'licenses/zstd-license.txt' = "$engine/build/compression/zstd-license.txt"
        'licenses/lz4-license.txt' = "$engine/build/compression/lz4-license.txt"
        'boreal-radeonrays.dll' = $p.BorealRadeonRaysRuntime
        'radeonrays-license.txt' = $licenses[0].FullPath
        'radeonrays-spdlog-license.txt' = $licenses[1].FullPath
    }
    foreach ($kernel in $inputs.Items.RadeonRaysKernel) {
        $files.Add("radeonrays-kernels/$([IO.Path]::GetFileName($kernel.FullPath))", $kernel.FullPath)
    }
    if ($Configuration -eq 'Release') {
        $files.Add('WinPixEventRuntime.dll', "$($p.WinPixEventRuntimeRoot)/bin/x64/WinPixEventRuntime.dll")
    }
    $sdkNotices = Join-Path $p.WindowsSdkDir "Licenses/$($p.TargetPlatformVersion)"
    return @{ Files = $files; PixRoot = $p.WinPixEventRuntimeRoot; SdkNotices = $sdkNotices }
}

function Get-SharedNotices([string]$Directory, [string]$SdkNotices) {
    $notices = @{
        'assimp.txt' = "$engine/third_party/assimp/source/LICENSE"
        'tinygltf.txt' = "$engine/third_party/tinygltf/source/LICENSE"
        'directxtex.txt' = "$engine/third_party/directxtex/LICENSE"
        'meshoptimizer.txt' = "$engine/third_party/meshoptimizer/LICENSE.md"
        'D3D12MA.txt' = "$engine/third_party/d3d12ma/LICENSE.txt"
        'xegtao.txt' = "$engine/shaders/xegtao/LICENSE"
        'sdk_license.rtf' = "$SdkNotices/sdk_license.rtf"
        'sdk_third_party_notices.rtf' = "$SdkNotices/sdk_third_party_notices.rtf"
        'RmlUi-LICENSE.txt' = "$engine/build/rmlui/RmlUi-6.2/LICENSE.txt"
        'FreeType-FTL.txt' = "$engine/build/rmlui/freetype-VER-2-13-3/docs/FTL.TXT"
    }
    $files = @{}
    foreach ($name in $notices.Keys) {
        Add-ProductFile $files $Directory "licenses/$name"
        Assert-StagedFile $files["licenses/$name"] $notices[$name]
    }
    return $files
}

$editorRuntime = Get-RuntimeFiles "$root/editor/Editor.vcxproj" 'Release'
$gameRuntime = Get-RuntimeFiles "$root/samples/borealshowcase/BorealShowcase.vcxproj" 'Deploy'
$common = Get-SharedNotices $game $gameRuntime.SdkNotices
Add-ProductFile $common $root 'LICENSE'
Add-ProductFile $common $root 'docs/windows-packages.md' 'README.md'

# Include the libraries compiled into the stock DLLs, even when they have no separate runtime file.
$bundled = @{
    'MathLib' = 'build/nrd/MathLib-11/LICENSE.txt'
    'ShaderMake' = 'build/nrd/ShaderMake-3f01623a76b092ac127d2debd79a672f55d77665/LICENSE.txt'
    'fmt' = 'build/radeonrays/spdlog-1.15.3/include/spdlog/fmt/bundled/fmt.license.rst'
    'RmlUi-containers' = 'build/rmlui/RmlUi-6.2/Include/RmlUi/Core/Containers/LICENSE.txt'
}
foreach ($name in $bundled.Keys) {
    Add-ProductFile $common $engine $bundled[$name] "licenses/$name.txt"
}

# Import dependencies of the Assimp build in scripts/build_assimp.ps1.
$contrib = 'third_party/assimp/source/contrib'
foreach ($source in 'clipper/License.txt','earcut-hpp/LICENSE','openddlparser/LICENSE','poly2tri/LICENSE',
                     'pugixml/LICENSE.md','rapidjson/license.txt','utf8cpp/doc/LICENSE','zlib/LICENSE') {
    $name = $source.Split('/')[0]
    Add-ProductFile $common $engine "$contrib/$source" "licenses/assimp-$name.txt"
}
Add-HeaderNotice $common 'assimp-minizip' "$contrib/unzip/unzip.h"
Add-HeaderNotice $common 'assimp-Open3DGC' "$contrib/Open3DGC/o3dgcAdjacencyInfo.h"
Add-HeaderNotice $common 'assimp-ArithmeticCodec' "$contrib/Open3DGC/o3dgcArithmeticCodec.h"
Add-HeaderNotice $common 'FidelityFX-SSSR' 'shaders/common/screenspace/fidelityfx_sssr_trace.hlsli'
Add-HeaderNotice $common 'RadeonRays-intersections' 'shaders/raytracing/traversal/radeon_intersections.hlsli'
Add-HeaderNotice $common 'JSON-for-Modern-CPP' 'third_party/tinygltf/source/json.hpp'
foreach ($name in 'stb_image','stb_image_write') {
    Add-HeaderNotice $common $name "third_party/tinygltf/source/$name.h" '(?s)ALTERNATIVE A - MIT License.*?(?=ALTERNATIVE B - Public Domain)'
}

function Get-ProductFiles([string]$Directory, [string]$Application, [hashtable]$Runtime) {
    $files = $common.Clone()
    foreach ($name in "$Application.exe",'config/input.json','config/settings.json') {
        Add-ProductFile $files $Directory $name
    }
    foreach ($name in $Runtime.Files.Keys) {
        Add-ProductFile $files $Directory $name
        Assert-StagedFile $files[$name] $Runtime.Files[$name]
    }
    if ($Application -eq 'Editor') {
        foreach ($notice in 'sdk_license.rtf','sdk_third_party_notices.rtf') {
            $files.Remove("licenses/$notice")
            Add-ProductFile $files $Runtime.SdkNotices $notice "licenses/$notice"
        }
        $blank = 'data/scenes/empty/empty.bscene'
        Add-ProductFile $files $Directory $blank
        Assert-StagedFile $files[$blank] "$root/editor/$blank"
        foreach ($name in 'SourceSans3-Regular.ttf','LICENSE-source-sans.md') {
            Add-ProductFile $files $Directory "fonts/$name"
            Assert-StagedFile $files["fonts/$name"] "$root/editor/assets/fonts/$name"
        }
        foreach ($name in 'game.slnx','game.vcxproj','gitignore','main.cpp','NuGet.Config') {
            Add-ProductFile $files $Directory "templates/$name.in"
            Assert-StagedFile $files["templates/$name.in"] "$root/editor/templates/$name.in"
        }
        foreach ($name in 'license','ThirdPartyNotices') {
            Add-ProductFile $files $Runtime.PixRoot "$name.txt" "licenses/WinPixEventRuntime-$name.txt"
        }
        Add-ProductFile $files $engine 'third_party/imgui/LICENSE.txt' 'licenses/ImGui.txt'
        Add-ProductFile $files $root 'editor/third_party/imguizmo/LICENSE' 'licenses/ImGuizmo.txt'
        # The compiled source credits additional contributors beyond the upstream LICENSE file.
        Add-HeaderNotice $files 'ImGuizmo-source' '../editor/third_party/imguizmo/ImGuizmo.cpp' '(?ms)^// The MIT License.*?^// SOFTWARE\.'
        Add-ProductFile $files $engine 'third_party/tracy/LICENSE' 'licenses/Tracy.txt'
        Add-HeaderNotice $files 'Tracy-SPSCQueue' 'third_party/tracy/public/client/tracy_SPSCQueue.h'
        Add-HeaderNotice $files 'Tracy-concurrentqueue' 'third_party/tracy/public/client/tracy_concurrentqueue.h' `
            '(?ms)^// Simplified BSD license:.*?^// EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE\.'
        Add-HeaderNotice $files 'RenderDoc' 'third_party/renderdoc/renderdoc_app.h'
        Add-ProductFile $files $root 'editor/third-party-notices.md' 'third-party-notices.md'
        Add-EditorShaders $files
        foreach ($name in 'geometry/gbuffer.hlsl','lighting/direct/deferred_lighting.hlsl','raytracing/traversal/dxr_trace.hlsl') {
            if (!$files.ContainsKey("shaders/$name")) { throw "Missing Editor shader $name." }
        }
    }
    else {
        foreach ($name in 'data/.pak-required','data/content.pak','data/ui/loading.rcss','data/ui/loading.rml',
                          'data/ui/fonts/LICENSE-source-sans.md','data/ui/fonts/SourceSans3-Regular.ttf','third-party-notices.md') {
            Add-ProductFile $files $Directory $name
            if ($name.StartsWith('data/ui/')) {
                Assert-StagedFile $files[$name] "$root/samples/borealshowcase/$name"
            }
        }
    }
    return $files
}

function Write-ProductArchive([hashtable]$Files, [string]$Path) {
    $archive = [IO.Compression.ZipFile]::Open($Path, [IO.Compression.ZipArchiveMode]::Create)
    try {
        # Archive order must not depend on the machine's current locale.
        [string[]]$names = $Files.Keys
        [Array]::Sort($names, [StringComparer]::Ordinal)
        foreach ($name in $names) {
            $entry = $archive.CreateEntry($name)
            $entry.LastWriteTime = $timestamp
            $stream = $entry.Open()
            try {
                $value = $Files[$name]
                if ($value -is [byte[]]) { $stream.Write($value, 0, $value.Length) }
                else {
                    $source = [IO.File]::OpenRead($value)
                    try { $source.CopyTo($stream) }
                    finally { $source.Dispose() }
                }
            }
            finally { $stream.Dispose() }
        }
    }
    finally { $archive.Dispose() }

    $archive = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        if ($archive.Entries.Count -ne $Files.Count) { throw "Incomplete archive $Path." }
        foreach ($entry in $archive.Entries) {
            $source = $Files[$entry.FullName]
            $stream = $entry.Open()
            try { $actual = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash }
            finally { $stream.Dispose() }
            if ($source -is [byte[]]) {
                $stream = [IO.MemoryStream]::new($source)
                try { $expected = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash }
                finally { $stream.Dispose() }
            }
            else { $expected = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash }
            if ($expected -ne $actual) { throw "Content mismatch in $Path for $($entry.FullName)." }
        }
    }
    finally { $archive.Dispose() }
}

$epoch = git.exe -C $root log -1 --format=%ct $revision
if ($LASTEXITCODE -ne 0 -or $epoch -notmatch '^[0-9]+$') { throw 'Cannot identify the revision timestamp.' }
$timestamp = [DateTimeOffset]::FromUnixTimeSeconds([long]$epoch)
$products = [ordered]@{
    Editor = Get-ProductFiles $editor 'Editor' $editorRuntime
    Showcase = Get-ProductFiles $game 'BorealShowcase' $gameRuntime
}
# A new directory prevents stale or partial output from being treated as this release.
$folder = (New-Item -Path $Destination -ItemType Directory).FullName
$checksums = foreach ($name in $products.Keys) {
    $filename = "Boreal-$name-$label-win64.zip"
    $path = Join-Path $folder $filename
    Write-Host "Packaging and verifying $filename"
    Write-ProductArchive $products[$name] "$path.partial"
    [IO.File]::Move("$path.partial", $path)
    "$((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant())  $filename"
}
[IO.File]::WriteAllLines("$folder/SHA256SUMS.txt", [string[]]$checksums, [Text.Encoding]::ASCII)
Write-Host "Verified $product build $number ($revision) in $folder"
