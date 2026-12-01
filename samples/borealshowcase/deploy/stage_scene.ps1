param(
    [Parameter(Mandatory = $true)][string]$ProjectRoot,
    [Parameter(Mandatory = $true)][string]$OutputRoot,
    [Parameter(Mandatory = $true)][string]$SceneName
)

$ErrorActionPreference = 'Stop'

function Read-JsonFile([string]$Path) {
    Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
}

function Require-File([string]$Path, [string]$Description) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Missing $Description for Deploy scene '$SceneName': $Path"
    }
}

function Read-GltfDocument([string]$Path) {
    switch ([IO.Path]::GetExtension($Path).ToLowerInvariant()) {
        '.gltf' { return Read-JsonFile $Path }
        '.glb' {
            $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
            try {
                if ($reader.ReadUInt32() -ne 0x46546C67 -or $reader.ReadUInt32() -ne 2) {
                    throw "Invalid glTF 2.0 binary header: $Path"
                }
                $length = $reader.ReadUInt32()
                $json_size = $reader.ReadUInt32()
                if ($length -ne $reader.BaseStream.Length -or $reader.ReadUInt32() -ne 0x4E4F534A -or
                    $json_size -gt ($reader.BaseStream.Length - $reader.BaseStream.Position)) {
                    throw "Invalid GLB JSON chunk: $Path"
                }
                return [Text.Encoding]::UTF8.GetString($reader.ReadBytes([int]$json_size)) | ConvertFrom-Json
            } finally {
                $reader.Dispose()
            }
        }
        default { throw "Selected-scene Deploy supports GLB and glTF models. Unsupported model: $Path" }
    }
}

function Add-ModelToPackage([string]$ModelPath) {
    Require-File $ModelPath 'model'
    if ($model_names.ContainsKey($ModelPath)) {
        return $model_names[$ModelPath]
    }

    $document = Read-GltfDocument $ModelPath
    $model_dir = [IO.Path]::GetDirectoryName($ModelPath)
    $model_prefix = $model_dir.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $package_dir = 'scenes/{0}/models/{1:D4}' -f $SceneName, $model_names.Count
    $model_name = '{0:D4}/{1}' -f $model_names.Count, [IO.Path]::GetFileName($ModelPath)
    $files["$package_dir/$([IO.Path]::GetFileName($ModelPath))"] = $ModelPath

    foreach ($resource in @($document.buffers) + @($document.images)) {
        $uri = [string]$resource.uri
        if (-not $uri -or $uri.StartsWith('data:', [StringComparison]::OrdinalIgnoreCase)) {
            continue
        }
        $relative = [Uri]::UnescapeDataString($uri)
        if ($relative -match '[:?#]' -or [IO.Path]::IsPathRooted($relative)) {
            throw "glTF resource URI '$uri' must refer to a local file: $ModelPath"
        }
        $dependency = [IO.Path]::GetFullPath((Join-Path $model_dir $relative))
        if (-not $dependency.StartsWith($model_prefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "glTF resource URI '$uri' must stay inside the model directory: $ModelPath"
        }
        Require-File $dependency "glTF resource '$uri' referenced by '$ModelPath'"
        $files["$package_dir/$($dependency.Substring($model_prefix.Length).Replace('\', '/'))"] = $dependency
    }

    $model_names[$ModelPath] = $model_name
    return $model_name
}

function Write-PackageJson([string]$Path, $Document) {
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path)) | Out-Null
    $json = ConvertTo-Json -InputObject $Document -Depth 100
    [IO.File]::WriteAllText($Path, $json + [Environment]::NewLine)
}

try {
    if ($SceneName -notmatch '\A[\p{L}\p{N}_-][\p{L}\p{N} _-]*\z' -or $SceneName.EndsWith(' ')) {
        throw "Invalid Deploy scene name: '$SceneName'"
    }

    $project_dir = [IO.Path]::GetFullPath($ProjectRoot)
    $output_data = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) 'data'
    $settings_path = Join-Path $project_dir 'data/settings.json'
    Require-File $settings_path 'settings file'
    $settings = Read-JsonFile $settings_path
    $engine_settings = [ordered]@{}
    foreach ($entry in $settings.engine) {
        foreach ($property in $entry.PSObject.Properties) {
            $engine_settings[$property.Name] = $property.Value
        }
    }
    $source_data = Join-Path $project_dir $engine_settings.data_root_path
    $scene_folder = "scenes/$SceneName"
    $scene_path = Join-Path $source_data "$scene_folder/$SceneName.json"
    Require-File $scene_path 'level file'
    $scene = Read-JsonFile $scene_path

    $files = @{}
    $model_names = @{}
    $input_name = $engine_settings.input_config_name
    if (-not $input_name) {
        $input_name = 'input'
    }
    if ($input_name -ne [IO.Path]::GetFileName($input_name)) {
        throw "Invalid input configuration name: '$input_name'"
    }
    $input_path = Join-Path $source_data "$input_name.json"
    Require-File $input_path 'input configuration'
    $files["$input_name.json"] = $input_path

    $source_models = Join-Path $source_data 'scenes'
    if ($scene.scene_path) {
        $source_models = Join-Path $source_models $scene.scene_path
    }
    $source_models = Join-Path $source_models 'models'

    $models = $scene.models
    if (-not $scene.PSObject.Properties['models']) {
        $legacy_name = @($scene.model_name, $scene.model_path, $scene.model) | Where-Object { $_ } | Select-Object -First 1
        if ($legacy_name) {
            $models = @([pscustomobject]@{ name = $legacy_name })
        }
        foreach ($property in @('model_name', 'model_path', 'model')) {
            $scene.PSObject.Properties.Remove($property)
        }
    }
    foreach ($model in $models) {
        if ($model.path) {
            $model_path = [string]$model.path
            if (-not [IO.Path]::IsPathRooted($model_path)) {
                $model_path = Join-Path $project_dir $model_path
            }
        } else {
            $model_path = Join-Path $source_models $model.name
        }
        $name = Add-ModelToPackage ([IO.Path]::GetFullPath($model_path))
        $model.PSObject.Properties.Remove('path')
        $model | Add-Member -NotePropertyName name -NotePropertyValue $name -Force
    }
    $scene | Add-Member -NotePropertyName models -NotePropertyValue @($models | Where-Object { $_ }) -Force
    $scene | Add-Member -NotePropertyName scene_path -NotePropertyValue $SceneName -Force

    if ($scene.environment) {
        $environment = Join-Path $source_data $scene.environment
        Require-File $environment 'environment'
        $scene.environment = "environments/$([IO.Path]::GetFileName($environment))"
        $files[$scene.environment] = $environment
    }

    foreach ($file in $files.GetEnumerator()) {
        $destination = Join-Path $output_data $file.Key
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination)) | Out-Null
        if (-not [string]::Equals($file.Value, [IO.Path]::GetFullPath($destination), [StringComparison]::OrdinalIgnoreCase)) {
            Copy-Item -LiteralPath $file.Value -Destination $destination -Force
        }
    }

    $engine_settings.data_root_path = 'data'
    $engine_settings.default_scene_name = $SceneName
    $engine_settings.input_config_name = $input_name
    $settings | Add-Member -NotePropertyName engine -NotePropertyValue $engine_settings -Force
    Write-PackageJson (Join-Path $output_data "$scene_folder/$SceneName.json") $scene
    Write-PackageJson (Join-Path $output_data 'settings.json') $settings
    Write-Output "Staged Deploy startup scene '$SceneName' in '$output_data'."
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
