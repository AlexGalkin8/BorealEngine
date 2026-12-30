# Run after building the Deploy texture cooker. The source data is read-only throughout.
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$sample = Join-Path $root 'samples/borealshowcase'
$cooker = Join-Path $root 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'
$stage = Join-Path $root 'engine/deploy/stage_scene.ps1'
$run = Join-Path $root ('engine/build/versioncheck/binary-' + [Guid]::NewGuid().ToString('N'))
$project = Join-Path $run 'complete'
$inputData = Join-Path $project 'data'
$output = Join-Path $run 'output'
$level = 'test_pbr_material'

function Invoke-BinaryStage([string]$source, [string]$expected = '') {
    $ErrorActionPreference = 'Continue'
    $messages = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $stage `
        -ProjectRoot $source -OutputRoot $output -TextureCooker $cooker -SceneName $level 2>&1 | ForEach-Object { $_.ToString() } | Out-String
    if ($expected) {
        if (!$LASTEXITCODE -or $messages -notmatch $expected) {
            throw "Expected staging failure matching '$expected'. $messages"
        }
    } elseif ($LASTEXITCODE -or $messages -notmatch 'Verified \d+ packaged files, 1 scenes') {
        throw "Expected a verified binary level. $messages"
    }
}

function Get-PublishedHashes {
    foreach ($path in 'data/content.pak', 'config/settings.json', 'config/input.json') {
        (Get-FileHash -LiteralPath (Join-Path $output $path)).Hash
    }
}

if (![IO.File]::Exists($cooker)) { throw "Build Deploy first. Missing $cooker" }
[IO.Directory]::CreateDirectory($inputData) | Out-Null
Copy-Item -LiteralPath (Join-Path $sample 'config') -Destination $project -Recurse
& $cooker --stage-products (Join-Path $sample 'data') $inputData $level
if ($LASTEXITCODE) { throw 'Cannot prepare the binary fixture.' }
Invoke-BinaryStage $project
$baseline = @(Get-PublishedHashes)
$cases = @(
    @{ Folder = 'models'; Filter = '*.bmesh'; Error = 'Missing mesh ' },
    @{ Folder = 'models'; Filter = '*.bmat'; Error = 'Missing material ' },
    @{ Folder = 'models'; Filter = '*.btex'; Error = "Material '.+\.bmat' requires missing texture " },
    @{ Folder = 'hdri'; Filter = '*.btex'; Error = 'Missing or invalid environment' }
)
foreach ($case in $cases) {
    $product = Get-ChildItem -LiteralPath (Join-Path $inputData $case.Folder) -Filter $case.Filter -Recurse -File | Select-Object -First 1
    if (!$product) { throw "No staged $($case.Filter) in $($case.Folder)." }
    $partial = Join-Path $run ("without-" + $case.Folder + $product.Extension)
    foreach ($file in Get-ChildItem -LiteralPath $project -Recurse -File) {
        if ($file.FullName -eq $product.FullName) { continue }
        $target = Join-Path $partial $file.FullName.Substring($project.Length + 1)
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target)) | Out-Null
        Copy-Item -LiteralPath $file.FullName -Destination $target
    }
    Invoke-BinaryStage $partial $case.Error
    if (Compare-Object $baseline @(Get-PublishedHashes) -SyncWindow 0) { throw 'Failed staging changed the published project.' }
    Write-Output "Rejected missing $($product.Name) and preserved the published project."
}
Invoke-BinaryStage $project
Write-Output 'PASS binary Deploy and retry'
