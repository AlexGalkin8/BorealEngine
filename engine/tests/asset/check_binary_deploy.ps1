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
$runner = if ($PSVersionTable.PSEdition -eq 'Core') { "$PSHOME/pwsh.exe" } else { "$PSHOME/powershell.exe" }

function Invoke-BinaryStage([string]$source, [string]$expected = '', [string]$recipe = '') {
    $ErrorActionPreference = 'Continue'
    $options = @()
    if ($recipe) { $options = @('-EnvironmentOverride', $recipe) }
    $messages = & $runner -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $stage `
        -ProjectRoot $source -OutputRoot $output -TextureCooker $cooker -SceneName $level @options 2>&1 | ForEach-Object { $_.ToString() } | Out-String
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
# A readable package can still be stale. Compare the selected products, not just the level names.
function Test-BinaryContents([string]$folder, [string]$expected = '', [string]$recipe = '') {
    $ErrorActionPreference = 'Continue'
    $options = @()
    if ($recipe) { $options = @('--environment', $recipe) }
    $messages = & $cooker --verify-package-products $folder $inputData @options $level 2>&1 | ForEach-Object { $_.ToString() } | Out-String
    if ($expected) {
        if (!$LASTEXITCODE -or $messages -notmatch $expected) { throw "Expected $expected. $messages" }
    } elseif ($LASTEXITCODE) { throw "Expected matching binary products. $messages" }
}

function New-TestPackage([string]$name) {
    $folder = Join-Path $run $name
    [IO.Directory]::CreateDirectory($folder) | Out-Null
    & $cooker --pack $copy (Join-Path $folder 'content.pak') | Out-Host
    if ($LASTEXITCODE) { throw "Cannot prepare $name." }
    return $folder
}

Test-BinaryContents (Join-Path $output 'data')
$copy = Join-Path $run 'copies'
Copy-Item -LiteralPath $inputData -Destination $copy -Recurse
$testTexture = Get-ChildItem -LiteralPath $copy -Filter '*.btex' -File -Recurse |
    Sort-Object Length -Descending | Select-Object -First 1
if (!$testTexture) { throw 'Expected a texture for the package comparison.' }
$bytes = [IO.File]::ReadAllBytes($testTexture.FullName)
$bytes[-1] = $bytes[-1] -bxor 1
[IO.File]::WriteAllBytes($testTexture.FullName, $bytes)
Test-BinaryContents (New-TestPackage 'stale') 'Packaged product differs'
$bytes[-1] = $bytes[-1] -bxor 1
[IO.File]::WriteAllBytes($testTexture.FullName, $bytes)
Rename-Item -LiteralPath $testTexture.FullName -NewName 'unselected.btex' -ErrorAction Stop
Test-BinaryContents (New-TestPackage 'renamed') 'Unexpected packaged path'
[IO.File]::WriteAllBytes($testTexture.FullName, $bytes)
Test-BinaryContents (New-TestPackage 'extra') 'Expected \d+ products, found \d+ packaged files'
if (Compare-Object $baseline @(Get-PublishedHashes) -SyncWindow 0) { throw 'Verification changed the published project.' }
Write-Output 'Rejected stale bytes, wrong paths and unselected products.'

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

# Stage the distribution version from a private copy. Keep the original document and environment.
$overrideFile = Join-Path $sample 'deploy/environment.json'
$originalScene = Join-Path $inputData "scenes/$level.bscene"
$originalSky = Join-Path $inputData 'hdri/ue_test_pbr_atmosphere.btex'
$previous = @((Get-FileHash -LiteralPath $originalScene, $originalSky).Hash)
$studio = Join-Path $sample 'data/hdri/material_studio.btex'
$replacement = Join-Path $inputData 'hdri/material_studio.btex'
Invoke-BinaryStage $project 'Missing or invalid environment' $overrideFile
Copy-Item -LiteralPath $studio -Destination $replacement
$broken = Join-Path $run 'invalid environment.json'
foreach ($field in 'scene_id','source_environment_id','environment_id') {
    $recipe = Get-Content -LiteralPath $overrideFile -Raw | ConvertFrom-Json
    $recipe.$field = 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee'
    [IO.File]::WriteAllText($broken, ($recipe | ConvertTo-Json))
    $errorText = switch ($field) {
        'scene_id' { 'Missing override scene' }
        'source_environment_id' { 'Environment override does not match' }
        'environment_id' { 'Missing or invalid environment' }
    }
    Invoke-BinaryStage $project $errorText $broken
}
$recipe = Get-Content -LiteralPath $overrideFile -Raw | ConvertFrom-Json
$recipe.environment_id = $recipe.source_environment_id
foreach ($invalid in '{', '{}', ($recipe | ConvertTo-Json)) {
    [IO.File]::WriteAllText($broken, $invalid)
    Invoke-BinaryStage $project 'Expected --environment' $broken
}
if (Compare-Object $baseline @(Get-PublishedHashes) -SyncWindow 0) { throw 'A broken recipe changed the published files.' }
Test-BinaryContents (Join-Path $output 'data') 'Unexpected packaged path|Packaged scene differs' $overrideFile
Invoke-BinaryStage $project '' $overrideFile
Test-BinaryContents (Join-Path $output 'data') '' $overrideFile
Test-BinaryContents (Join-Path $output 'data') 'Unexpected packaged path|Packaged product differs|Missing or resized product'
$copy = Join-Path $run 'distribution'
& $cooker --stage-products $inputData $copy --environment $overrideFile $level
if ($LASTEXITCODE) { throw 'Cannot prepare the private release variant.' }
if ((Test-Path -LiteralPath "$copy/hdri/ue_test_pbr_atmosphere.btex") -or
    (Get-FileHash -LiteralPath "$copy/hdri/material_studio.btex").Hash -ne (Get-FileHash -LiteralPath $studio).Hash) {
    throw 'Expected the original studio texture and no reference sky in the release selection.'
}
Copy-Item -LiteralPath $originalScene -Destination "$copy/scenes/$level.bscene" -Force
Test-BinaryContents (New-TestPackage 'stale-scene') 'Packaged scene differs' $overrideFile
if (Compare-Object $previous @((Get-FileHash -LiteralPath $originalScene, $originalSky).Hash) -SyncWindow 0) {
    throw 'Staging modified the development scene or reference sky.'
}
Write-Output 'PASS environment override, original product hashes and stale release rejection'
