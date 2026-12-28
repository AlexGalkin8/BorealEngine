# Cook the built-in levels without changing the editable project or its Deploy selection.
[CmdletBinding()]
param(
    [ValidateSet('borealshowcase', 'borealterrain', 'editor')]
    [string[]]$Projects = @('borealshowcase', 'borealterrain', 'editor'),
    [string]$ImportRoot,
    [switch]$PublishShowcase
)

$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$cooker = Join-Path $repo 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'

function Complete-SceneCook([string]$Source, [string]$Output, [string[]]$Names, [bool]$ReloadLoose) {
    $loose = Join-Path $Output 'data'
    $packed = Join-Path $Output 'packed/data'
    foreach ($name in $Names) {
        if (![IO.File]::Exists((Join-Path $loose "scenes/$name.bscene")) -and
            ![IO.File]::Exists((Join-Path $loose "scenes/$name/$name.bscene"))) {
            throw "Missing binary scene '$name'."
        }
    }
    if ($ReloadLoose) {
        & $cooker $loose @Names
        if ($LASTEXITCODE) { throw "Could not reload loose scenes in $loose." }
    }
    [IO.Directory]::CreateDirectory($packed) | Out-Null
    & $cooker --pack $loose (Join-Path $packed 'content.pak')
    if ($LASTEXITCODE) { throw "Cannot create archive in $packed." }
    [IO.File]::WriteAllText((Join-Path $packed '.pak-required'), 'BPAK')
    & $cooker --verify-package $packed @Names
    if ($LASTEXITCODE) { throw "Archive verification failed in $packed." }

    foreach ($root in $loose, $packed) {
        $settings = Get-Content -LiteralPath (Join-Path $Source 'settings.json') -Encoding UTF8 -Raw | ConvertFrom-Json
        $config = $settings.engine | Where-Object { $_.PSObject.Properties['data_root_path'] }
        $config.data_root_path = $root.Replace('\', '/')
        $configDir = Join-Path (Split-Path -Parent $root) 'config'
        [IO.Directory]::CreateDirectory($configDir) | Out-Null
        [IO.File]::WriteAllText((Join-Path $configDir 'settings.json'), (ConvertTo-Json -InputObject $settings -Depth 64))
        $inputName = ($settings.engine | Where-Object { $_.PSObject.Properties['input_config_name'] }).input_config_name
        if (!$inputName) { $inputName = 'input' }
        if ($inputName -eq 'settings' -or $inputName -ne [IO.Path]::GetFileName($inputName)) {
            throw "Invalid input configuration name: '$inputName'"
        }
        Copy-Item -LiteralPath (Join-Path $Source "$inputName.json") -Destination $configDir
        if (Test-Path -LiteralPath (Join-Path (Split-Path -Parent $Source) 'data/ui')) {
            Copy-Item -LiteralPath (Join-Path (Split-Path -Parent $Source) 'data/ui') -Destination $root -Recurse
        }
    }
    Write-Output "Verified $($Names.Count) scenes. Launch with --settings `"$configDir/settings.json`""
}

function Publish-ShowcaseAssets([string]$Output, [string[]]$Names) {
    $base = Join-Path $repo 'samples/borealshowcase'
    $runtime = Join-Path $base 'data'
    $incoming = Join-Path $Output 'incoming'
    $backup = Join-Path $Output 'previous'
    New-Item -ItemType Directory -Path $incoming, $backup | Out-Null
    & $cooker --stage-reimport (Join-Path $Output 'data') $incoming $runtime @Names
    if ($LASTEXITCODE) { throw 'Cannot match imported assets to the Showcase project layout.' }
    # Only replace matched project files. Other levels, unreferenced products and empty folders stay intact.
    $installed = [Collections.Generic.List[string]]::new()
    try {
        foreach ($file in Get-ChildItem -LiteralPath $incoming -File -Recurse -Force) {
            $relative = $file.FullName.Substring($incoming.Length + 1)
            $target = Join-Path $runtime $relative
            $saved = Join-Path $backup $relative
            for ($path = $target; $path -ne $runtime; $path = Split-Path -Parent $path) {
                if ([IO.File]::GetAttributes($path) -band [IO.FileAttributes]::ReparsePoint) {
                    throw "Cannot publish through a link: $path"
                }
            }
            [IO.Directory]::CreateDirectory((Split-Path -Parent $saved)) | Out-Null
            [IO.File]::Replace($file.FullName, $target, $saved)
            $installed.Add($relative)
        }
    } catch {
        foreach ($relative in $installed) {
            [IO.File]::Replace((Join-Path $backup $relative), (Join-Path $runtime $relative), (Join-Path $incoming $relative))
        }
        throw
    }
}

if ($MyInvocation.InvocationName -eq '.') { return }
if (![IO.File]::Exists($cooker)) { throw 'Build Showcase Deploy x64 first.' }
if ($ImportRoot -and $Projects.Count -ne 1) { throw 'Select exactly one project for import.' }
if ($PublishShowcase -and (!$ImportRoot -or $Projects[0] -ne 'borealshowcase')) {
    throw 'Publishing requires an explicit Showcase import root. This replaces editable binary levels.'
}
$batch = 'cooked-scenes-' + [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
foreach ($project in $Projects) {
    $base = if ($project -eq 'editor') { Join-Path $repo 'editor' } else { Join-Path $repo "samples/$project" }
    $configRoot = Join-Path $base 'config'
    $source = if ($ImportRoot) { (Resolve-Path -LiteralPath $ImportRoot).Path } else { Join-Path $base 'data' }
    $legacy = @()
    $output = Join-Path $base "build/$batch"
    $binary = @(Get-ChildItem -LiteralPath (Join-Path $source 'scenes') -File -Filter *.bscene | ForEach-Object BaseName)
    $names = $binary + @(foreach ($folder in Get-ChildItem -LiteralPath (Join-Path $source 'scenes') -Directory) {
        if ($folder.Name -in $binary) { continue }
        $scene = Join-Path $folder.FullName ($folder.Name + '.json')
        if ([IO.File]::Exists([IO.Path]::ChangeExtension($scene, '.bscene'))) {
            $binary += $folder.Name
            $folder.Name
        } elseif ([IO.File]::Exists($scene)) {
            $legacy += $folder.Name
            $folder.Name
        }
    })
    if (!$names.Count) { throw "No scenes found in $source." }
    New-Item -ItemType Directory -Path $output | Out-Null
    if ($binary.Count) {
        & $cooker --stage-products $source (Join-Path $output 'data') @binary
        if ($LASTEXITCODE) { throw "Cannot stage binary products from $source." }
    }
    foreach ($name in $legacy) {
        & $cooker --scene $source $name (Join-Path $output 'data')
        if ($LASTEXITCODE) { throw "Cannot cook $project/$name. Check the GUID references and source files." }
    }
    Complete-SceneCook $configRoot $output $names ($legacy.Count -gt 0)
    if ($PublishShowcase -and $project -eq 'borealshowcase') { Publish-ShowcaseAssets $output $names }
}
