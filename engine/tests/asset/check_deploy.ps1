# Run from an x64 Native Tools prompt after a Showcase Deploy x64 build. All mutations stay in a unique fixture directory.
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$showcase = Join-Path $repo 'samples/borealshowcase'
$cooker = Join-Path $repo 'engine/build/bin/texturecooker/x64/Deploy/BorealTextureCooker.exe'
$stage = Join-Path $repo 'engine/deploy/stage_scene.ps1'
$run = Join-Path $repo ('engine/build/versioncheck/package-' + [Guid]::NewGuid().ToString('N'))
$output = Join-Path $run 'output'
$project = Join-Path $run 'project'
$data = Join-Path $output 'data'
$source = Join-Path $project 'data'
[IO.Directory]::CreateDirectory((Join-Path $source 'scenes')) | Out-Null
$configDir = Join-Path $project 'config'
[IO.Directory]::CreateDirectory($configDir) | Out-Null
foreach ($file in 'settings.json', 'input.json') {
    Copy-Item -LiteralPath (Join-Path $showcase "config/$file") -Destination $configDir
}
foreach ($level in 'motion_vectors', 'test_pbr_material') {
    Copy-Item -LiteralPath (Join-Path $showcase "authoring/scenes/$level") -Destination (Join-Path $source 'scenes') -Recurse
}
[IO.Directory]::CreateDirectory((Join-Path $source 'environments')) | Out-Null
foreach ($file in 'ue_test_pbr_atmosphere.hdr', 'ue_test_pbr_atmosphere.hdr.meta') {
    Copy-Item -LiteralPath (Join-Path $showcase "authoring/environments/$file") -Destination (Join-Path $source 'environments')
}

function Invoke-StageCheck([string]$levels, [bool]$expectFailure = $false, [bool]$encrypt = $false) {
    $options = @('-ProjectRoot', $project, '-OutputRoot', $output, '-TextureCooker', $cooker, '-SceneName', 'motion_vectors')
    if ($encrypt) { $options += '-Encrypt' }
    if ($levels) { $options += @('-SceneList', $levels) }
    & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $stage @options
    if (($LASTEXITCODE -ne 0) -ne $expectFailure) { throw "Unexpected staging result for '$levels'." }
}

Invoke-StageCheck 'motion_vectors|test_pbr_material'
$artifacts = @(Get-ChildItem -LiteralPath $data -File -Recurse)
foreach ($file in $artifacts) {
    if ($file.Extension -in '.glb', '.gltf', '.png', '.hdr', '.meta', '.obj', '.fbx' -or
        $file.Extension -eq '.json') {
        throw "Source file in cooked output: $file"
    }
}
$published = Join-Path $data 'content.pak'
if (!(Test-Path -LiteralPath $published) -or !(Test-Path -LiteralPath (Join-Path $data '.pak-required')) -or
    @($artifacts | Where-Object { $_.Extension -in '.bscene', '.bmat', '.btex', '.bmesh', '.lod' }).Count) {
    throw 'Expected one archive without loose products.'
}
$fullSize = (Get-Item $published).Length
$settings = Get-Content -LiteralPath (Join-Path $output 'config/settings.json') -Raw | ConvertFrom-Json
if (!(Test-Path -LiteralPath (Join-Path $output 'config/input.json'))) { throw 'Missing input configuration.' }
if ($settings.engine.default_scene_name -ne 'motion_vectors') { throw 'Wrong startup level.' }

# A failed config publication must roll back the data directory too.
$publishedConfig = Join-Path $output 'config'
$savedConfig = Join-Path $run 'saved-config'
[IO.Directory]::Move($publishedConfig, $savedConfig)
try {
    [IO.File]::WriteAllText($publishedConfig, 'occupied')
    Invoke-StageCheck 'motion_vectors' $true
    if ((Get-Item $published).Length -ne $fullSize) { throw 'Failed to restore package.' }
} finally {
    [IO.File]::Delete($publishedConfig)
    [IO.Directory]::Move($savedConfig, $publishedConfig)
}

# Break a valid source sidecar so the cooker fails after staging has begun.
$sidecar = Join-Path $source 'scenes/test_pbr_material/test_pbr_material.json.meta'
[IO.File]::WriteAllText($sidecar, '{}')
$before = [Convert]::ToBase64String([IO.File]::ReadAllBytes($published))
Invoke-StageCheck 'motion_vectors|test_pbr_material' $true
if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($published)) -ne $before) { throw 'Failed cook changed published products.' }

Invoke-StageCheck ''
if ((Get-Item $published).Length -ge $fullSize) {
    throw 'Stale products survived a change in level selection.'
}
function Assert-Rejected {
    & $cooker --verify-package $data motion_vectors
    if ($LASTEXITCODE -ne 1) { throw "Expected a controlled rejection. Exit $LASTEXITCODE" }
}
$key = [IO.Path]::GetTempFileName()
$saved = $env:BOREAL_PAK_KEY_FILE
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try {
    $bytes = New-Object byte[] 32
    $rng.GetBytes($bytes)
    [IO.File]::WriteAllBytes($key, $bytes)
    $env:BOREAL_PAK_KEY_FILE = $key
    $products = Join-Path $run 'products'
    & $cooker --scene (Join-Path $showcase 'authoring') test_pbr_material $products
    if ($LASTEXITCODE) { throw 'Could not cook archive fixture.' }
    # Force cross-block reads even on a tiny scene.
    $payload = New-Object byte[] 800000
    $rng.GetBytes($payload)
    [IO.File]::WriteAllBytes((Join-Path $products 'fixture.bmesh'), $payload)
    $checker = Join-Path $run 'packagecheck.exe'
    $object = Join-Path $run 'packagecheck.obj'
    $implementation = Join-Path $run 'package.obj'
    $compiler = Join-Path $repo 'engine/source/core/source/package.cpp'
    $test = Join-Path $PSScriptRoot 'packagecheck.cpp'
    $headers = Join-Path $repo 'engine/include'
    & cl /nologo /std:c++20 /O2 /EHsc /DNOMINMAX "/I$headers" /c $compiler "/Fo$implementation"
    if ($LASTEXITCODE) { throw 'Package reader build failed.' }
    & cl /nologo /std:c++20 /O2 /EHsc /DNOMINMAX "/I$headers" $test $implementation "/Fo$object" "/Fe$checker"
    if ($LASTEXITCODE) { throw 'Package check build failed.' }
    & $checker $products $run
    if ($LASTEXITCODE) { throw 'Package read mismatch.' }
    Invoke-StageCheck '' $false $true
    $archive = [IO.File]::ReadAllBytes($published)
    foreach ($offset in 32, ($archive.Length - 1)) {
        $archive[$offset] = $archive[$offset] -bxor 1
        [IO.File]::WriteAllBytes($published, $archive)
        Assert-Rejected
        $archive[$offset] = $archive[$offset] -bxor 1
        [IO.File]::WriteAllBytes($published, $archive)
    }
    $rng.GetBytes($bytes)
    [IO.File]::WriteAllBytes($key, $bytes)
    Assert-Rejected
    $env:BOREAL_PAK_KEY_FILE = $null
    Assert-Rejected
} finally {
    $env:BOREAL_PAK_KEY_FILE = $saved
    $rng.Dispose()
    Remove-Item -LiteralPath $key
}
# A project can still contain levels authored before the GUID migration.
$legacy = Join-Path $source 'scenes/legacy'
[IO.Directory]::CreateDirectory((Join-Path $legacy 'models')) | Out-Null
Copy-Item -LiteralPath (Join-Path $source 'scenes/motion_vectors/models/box.gltf') -Destination (Join-Path $legacy 'models')
$doc = Get-Content -LiteralPath (Join-Path $source 'scenes/motion_vectors/motion_vectors.json') -Raw | ConvertFrom-Json
$doc.name = 'legacy'
$doc.scene_path = 'legacy'
foreach ($model in $doc.models) { $model.PSObject.Properties.Remove('asset_id') }
[IO.File]::WriteAllText((Join-Path $legacy 'legacy.json'), (ConvertTo-Json -InputObject $doc -Depth 64))
Invoke-StageCheck 'motion_vectors|legacy'
if (!(Test-Path -LiteralPath (Join-Path $data 'scenes/legacy/legacy.json')) -or
    !(Test-Path -LiteralPath (Join-Path $data 'scenes/motion_vectors.bscene'))) {
    throw 'Mixed legacy and cooked staging failed.'
}
$terrain = Join-Path $run 'terrain'
[IO.Directory]::CreateDirectory($terrain) | Out-Null
Copy-Item -LiteralPath (Join-Path $repo 'samples/borealterrain/import') -Destination (Join-Path $terrain 'data') -Recurse
foreach ($config in 'settings.json', 'input.json') {
    Copy-Item -LiteralPath (Join-Path $repo "samples/borealterrain/config/$config") -Destination (Join-Path $terrain 'data')
}
$grass = 'models/grass_tuft/grass_tuft.gltf'
$guid = (Get-Content (Join-Path $terrain "data/$grass.meta") -Raw | ConvertFrom-Json).guid
$scene = Join-Path $terrain 'data/scenes/terrain_test/terrain_test.json'
$doc = Get-Content $scene -Raw | ConvertFrom-Json
$doc | Add-Member -NotePropertyName foliage -NotePropertyValue @{asset=$grass; asset_id=$guid; instances=@(, @(0,0,1,0))}
[IO.File]::WriteAllText($scene, (ConvertTo-Json -InputObject $doc -Depth 64))
& powershell.exe -NoProfile -NonInteractive -ExecutionPolicy RemoteSigned -File $stage -ProjectRoot $terrain -OutputRoot $output -TextureCooker $cooker -SceneName terrain_test
if ($LASTEXITCODE -or !(Test-Path $published)) { throw 'Terrain and foliage packaging failed.' }
Write-Output 'Deploy selection, rollback, encryption, damage rejection, legacy compatibility, terrain and foliage passed.'
exit 0
