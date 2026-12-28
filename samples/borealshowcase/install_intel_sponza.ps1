param(
    [Parameter(Mandatory = $true)]
    [string]$ArchivePath
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

$scene_directory = Join-Path $PSScriptRoot 'authoring/scenes/intel_sponza'
$model_directory = Join-Path $scene_directory 'models'
$archive = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $ArchivePath).Path)
try {
    $manifests = @($archive.Entries | Where-Object Name -like 'NewSponza_Main*.gltf')
    if ($manifests.Count -ne 1) {
        throw 'Expected one NewSponza_Main glTF document in the Intel base scene archive.'
    }

    $manifest = $manifests[0]
    $prefix = $manifest.FullName.Substring(0, $manifest.FullName.Length - $manifest.Name.Length)
    $reader = [IO.StreamReader]::new($manifest.Open())
    try {
        $document = $reader.ReadToEnd() | ConvertFrom-Json
    } finally {
        $reader.Dispose()
    }

    $files = @{}
    $files[$manifest.Name] = $manifest
    $model_prefix = [IO.Path]::GetFullPath($model_directory) + [IO.Path]::DirectorySeparatorChar
    foreach ($resource in @($document.buffers) + @($document.images)) {
        $uri = [string]$resource.uri
        if (!$uri -or $uri.StartsWith('data:')) {
            continue
        }
        $relative = [Uri]::UnescapeDataString($uri).Replace('\', '/')
        $destination = [IO.Path]::GetFullPath((Join-Path $model_directory $relative))
        if ([IO.Path]::IsPathRooted($relative) -or [Uri]::IsWellFormedUriString($uri, [UriKind]::Absolute) -or !$destination.StartsWith($model_prefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Expected a model-relative glTF resource: $uri"
        }
        $entry = $archive.GetEntry($prefix + $relative)
        if (!$entry) {
            throw "Archive entry referenced by glTF is missing: $relative"
        }
        $files[$relative] = $entry
    }

    $environment = $archive.GetEntry($prefix + 'textures/kloppenheim_05_4k.hdr')
    $credits = $archive.GetEntry($prefix + 'credits_license.txt')
    if (!$environment -or !$credits) {
        throw 'The Intel archive must contain the HDR environment and credits.'
    }

    foreach ($file in $files.GetEnumerator()) {
        $destination = Join-Path $model_directory $file.Key
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination)) | Out-Null
        [IO.Compression.ZipFileExtensions]::ExtractToFile($file.Value, $destination, $true)
    }

    $environment_directory = Join-Path $scene_directory 'environment'
    [IO.Directory]::CreateDirectory($environment_directory) | Out-Null
    [IO.Compression.ZipFileExtensions]::ExtractToFile($environment, (Join-Path $environment_directory $environment.Name), $true)
    [IO.Compression.ZipFileExtensions]::ExtractToFile($credits, (Join-Path $scene_directory $credits.Name), $true)

    $scene = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'intel_sponza.scene.json') | ConvertFrom-Json
    $scene.models[0].name = $manifest.Name
    $scene_json = $scene | ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText((Join-Path $scene_directory 'intel_sponza.json'), $scene_json + [Environment]::NewLine)
    Write-Output "Installed Intel Sponza ($($files.Count) model files) in $scene_directory"
} finally {
    $archive.Dispose()
}
