param(
    [Parameter(Mandatory = $true)][string]$ProjectRoot,
    [Parameter(Mandatory = $true)][string]$OutputRoot,
    [Parameter(Mandatory = $true)][string]$TextureCooker,
    [string]$SceneName,
    [string]$SceneList,
    [string]$LegacyBackupRoot,
    [string]$EnvironmentOverride,
    [switch]$Encrypt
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
        default { throw "Selected-scene Deploy supports GLB, glTF, and OBJ models. Unsupported model: $Path" }
    }
}

function Add-ObjDependencies([string]$ModelPath, [string]$PackageDirectory) {
    $root = [IO.Path]::GetDirectoryName($ModelPath)
    $prefix = $root.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $addFile = {
        param([string]$Directory, [string]$Reference)
        $path = [IO.Path]::GetFullPath((Join-Path $Directory $Reference))
        if (!$path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "OBJ resource '$Reference' must stay inside the model directory: $ModelPath"
        }
        Require-File $path "OBJ resource '$Reference'"
        $files["$PackageDirectory/$($path.Substring($prefix.Length).Replace('\', '/'))"] = $path
        return $path
    }
    foreach ($line in [IO.File]::ReadLines($ModelPath)) {
        if ($line -notmatch '^\s*mtllib\s+([^#]+)') {
            continue
        }
        $reference = $Matches[1].Trim().Trim('"')
        $libraries = if (Test-Path -LiteralPath (Join-Path $root $reference) -PathType Leaf) {
            $reference
        } else {
            [regex]::Matches($Matches[1].Trim(), '"[^"]+"|\S+') | ForEach-Object { $_.Value.Trim('"') }
        }
        foreach ($library in $libraries) {
            $material = & $addFile $root $library
            foreach ($entry in [IO.File]::ReadLines($material)) {
                if ($entry -match '^\s*(?:map_\S+|bump|norm|disp|decal|refl)\s+([^#]+)') {
                    $image = $Matches[1].Trim()
                    if ($image.StartsWith('-')) {
                        $tokens = [regex]::Matches($image, '"[^"]+"|\S+')
                        $image = $tokens[$tokens.Count - 1].Value
                    }
                    $null = & $addFile ([IO.Path]::GetDirectoryName($material)) $image.Trim('"')
                }
            }
        }
    }
}


function Add-ModelToPackage([string]$ModelPath) {
    Require-File $ModelPath 'model'
    if ($model_names.ContainsKey($ModelPath)) {
        return $model_names[$ModelPath]
    }

    $model_dir = [IO.Path]::GetDirectoryName($ModelPath)
    $model_prefix = $model_dir.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $package_dir = 'scenes/{0}/models/{1:D4}' -f $SceneName, $model_names.Count
    $model_name = '{0:D4}/{1}' -f $model_names.Count, [IO.Path]::GetFileName($ModelPath)
    $files["$package_dir/$([IO.Path]::GetFileName($ModelPath))"] = $ModelPath

    if ([IO.Path]::GetExtension($ModelPath) -ieq '.obj') {
        Add-ObjDependencies $ModelPath $package_dir
        $model_names[$ModelPath] = $model_name
        return $model_name
    }

    $document = Read-GltfDocument $ModelPath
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

function Get-LevelForPackage([string]$SceneName) {
    $scene_folder = "scenes/$SceneName"
    if ([IO.File]::Exists((Join-Path $source_data "scenes/$SceneName.bscene")) -or
        [IO.File]::Exists((Join-Path $source_data "$scene_folder/$SceneName.bscene"))) {
        $binary_levels.Add($SceneName)
        return
    }
    $scene_path = Join-Path $source_data "$scene_folder/$SceneName.json"
    Require-File $scene_path 'level file'
    $scene = Read-JsonFile $scene_path
    # Validate before rewriting paths or letting ConvertTo-Json normalize numeric types.
    # Keep this input contract in sync with scene/sceneformat.h.
    $format = $scene.PSObject.Properties['format_version']
    $writer = $scene.PSObject.Properties['engine_version']
    if ($format) {
        if (($format.Value -isnot [int] -and $format.Value -isnot [long]) -or $format.Value -ne 1) {
            throw "Unsupported scene format '$($format.Value)' in '$scene_path'. Expected format 1."
        }
        if ($writer -and ($writer.Value -isnot [string] -or !$writer.Value.Length)) {
            throw "Invalid engine_version in '$scene_path'."
        }
    } elseif ($writer) {
        throw "Missing format_version in '$scene_path'."
    } else {
        $scene | Add-Member -NotePropertyName format_version -NotePropertyValue 1
        $engineVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($TextureCooker).ProductVersion
        if ($engineVersion) {
            $scene | Add-Member -NotePropertyName engine_version -NotePropertyValue $engineVersion
        }
    }
    # Keep path validation for both output formats. Only legacy levels publish source dependencies.
    $files = @{}
    $cook = $scene.models -is [array] -and (!$scene.environment -or $scene.environment_id) -and
        [IO.File]::Exists("$scene_path.meta")
    foreach ($entry in $scene.models) {
        if (!$entry.asset_id) { $cook = $false }
    }
    foreach ($layer in 'terrain_material', 'terrain_cover', 'foliage') {
        if ($scene.$layer -and !$scene.$layer.asset_id) { $cook = $false }
    }
    # Resolve IDs before relocating assets. Packaged scenes use the resulting package-local paths.
    if ($scene.PSObject.Properties['environment_id'] -or
        ($scene.models | Where-Object { $_ -and $_.PSObject.Properties['asset_id'] }) -or
        (@($scene.terrain_material, $scene.terrain_cover, $scene.foliage) | Where-Object { $_ -and $_.PSObject.Properties['asset_id'] })) {
        $resolved = [IO.Path]::GetTempFileName()
        try {
            & $TextureCooker --resolve-assets $source_data $scene_path $resolved | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "Cannot resolve asset references for '$SceneName'."
            }
            $references = Read-JsonFile $resolved
            foreach ($key in @('models', 'environment', 'terrain_material', 'terrain_cover', 'foliage')) {
                if ($references.PSObject.Properties[$key]) {
                    $scene | Add-Member -NotePropertyName $key -NotePropertyValue $references.$key -Force
                }
            }
            $scene.PSObject.Properties.Remove('environment_id')
        } finally {
            Remove-Item -LiteralPath $resolved -Force
        }
    }
    $model_names = @{}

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

    foreach ($layer in @('terrain_material', 'terrain_cover', 'foliage')) {
        if (-not $scene.PSObject.Properties[$layer]) {
            continue
        }
        $asset_type = 'Terrain material asset'
        $extensions = @('.gltf', '.glb')
        if ($layer -eq 'foliage') {
            $asset_type = 'Foliage model'
            $extensions += '.obj'
        }
        $asset = $scene.$layer.asset
        if ($asset -isnot [string] -or [string]::IsNullOrWhiteSpace($asset) -or [IO.Path]::IsPathRooted($asset)) {
            throw "$asset_type must be a data-root-relative model in level '$SceneName'."
        }
        $source_prefix = [IO.Path]::GetFullPath($source_data).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
        $asset_path = [IO.Path]::GetFullPath((Join-Path $source_data $asset))
        if (-not $asset_path.StartsWith($source_prefix, [StringComparison]::OrdinalIgnoreCase) -or
            [IO.Path]::GetExtension($asset_path) -notin $extensions) {
            throw "$asset_type must stay inside the data root and use a supported extension in level '$SceneName': $asset"
        }
        $name = Add-ModelToPackage $asset_path
        $scene.$layer.asset = "$scene_folder/models/$name"
    }

    if ($scene.environment) {
        $environment = Join-Path $source_data $scene.environment
        Require-File $environment 'environment'
        $scene.environment = "$scene_folder/environment/$([IO.Path]::GetFileName($environment))"
        $files[$scene.environment] = $environment
    }
    if ($cook) {
        $cooked_levels.Add($SceneName)
    } else {
        Write-Warning "Level '$SceneName' requires legacy source staging (missing GUIDs)."
        foreach ($file in $files.GetEnumerator()) { $package_files[$file.Key] = $file.Value }
        $scenes[$SceneName] = $scene
    }
}

function Write-PackageData([string]$Destination) {
    foreach ($file in $package_files.GetEnumerator()) {
        $destination_file = Join-Path $Destination $file.Key
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination_file)) | Out-Null
        if (-not [string]::Equals($file.Value, [IO.Path]::GetFullPath($destination_file), [StringComparison]::OrdinalIgnoreCase)) {
            Copy-Item -LiteralPath $file.Value -Destination $destination_file -Force
        }
    }

    foreach ($name in $scenes.Keys) {
        Write-PackageJson (Join-Path $Destination "scenes/$name/$name.json") $scenes[$name]
    }

    $options = @()
    if ($EnvironmentOverride) {
        Require-File $EnvironmentOverride 'environment override'
        if ($binary_levels.Count -ne $level_names.Count) { throw 'Environment overrides require native binary scenes.' }
        $options = @('--environment', $EnvironmentOverride)
    }
    if ($binary_levels.Count) {
        & $TextureCooker --stage-products $source_data $Destination @options @binary_levels
        if ($LASTEXITCODE) { throw 'Cannot resolve the selected binary levels or their dependencies.' }
        if ($binary_levels.Count -eq $level_names.Count) { return }
    }
    foreach ($name in $cooked_levels) {
        & $TextureCooker --scene $source_data $name $Destination
        if ($LASTEXITCODE -ne 0) { throw "Failed to cook binary scene '$name'." }
        Require-File (Join-Path $Destination "scenes/$name.bscene") 'cooked scene'
    }

    # Reopen the staged selection through the runtime loader and prepare remaining source textures.
    & $TextureCooker $Destination @level_names
    if ($LASTEXITCODE -ne 0) {
        throw "Texture cooker failed for Deploy levels '$($level_names -join ', ')' with exit code $LASTEXITCODE."
    }
}

function Move-DeployDirectory([string]$Source, [string]$Destination) {
    # Windows can briefly hold files open after cooking. Never overwrite a conflicting destination.
    for ($attempt = 0; ; ++$attempt) {
        try {
            [IO.Directory]::Move($Source, $Destination)
            return
        } catch {
            $code = $_.Exception.GetBaseException().HResult -band 0xffff
            if ($attempt -ge 5 -or $code -notin 5, 32, 33 -or [IO.Directory]::Exists($Destination)) {
                throw
            }
            Start-Sleep -Milliseconds (50 * ($attempt + 1))
        }
    }
}

function Replace-PackageData {
    foreach ($source in $source_data, $config_dir) {
        $source_root = [IO.Path]::GetFullPath($source).TrimEnd('\', '/') + '\'
        foreach ($destination in $output_data, $output_config) {
            $destination_root = [IO.Path]::GetFullPath($destination).TrimEnd('\', '/') + '\'
            if ($source_root.StartsWith($destination_root, [StringComparison]::OrdinalIgnoreCase) -or
                $destination_root.StartsWith($source_root, [StringComparison]::OrdinalIgnoreCase)) {
                throw "Deploy output must stay outside project data and configuration: $destination"
            }
        }
    }
    $marker = '.boreal-deploy-project'
    if ([IO.Directory]::Exists($output_config) -and ![IO.File]::Exists((Join-Path $output_config $marker))) {
        throw "Cannot replace config without a Deploy project marker: $output_config"
    }
    $migrate = [IO.Directory]::Exists($output_data) -and ![IO.File]::Exists((Join-Path $output_data $marker))
    if ($migrate -and (!$LegacyBackupRoot -or ![IO.File]::Exists((Join-Path $output_data 'settings.json')) -or
        ![IO.File]::Exists((Join-Path $output_data "scenes/$SceneName/$SceneName.json")))) {
        throw "Cannot replace data without a Deploy project marker: $output_data"
    }

    # Stage the full selection before publishing it, including when a level was removed from the selection.
    $output_dir = [IO.Path]::GetDirectoryName($output_data)
    $scratch = Join-Path $output_dir ('.deploy-data-' + [Guid]::NewGuid().ToString('N'))
    [IO.Directory]::CreateDirectory($scratch) | Out-Null
    $staging = Join-Path $scratch 'data'
    $staging_config = Join-Path $scratch 'config'
    $previous_config = Join-Path $scratch 'previous-config'
    $previous = Join-Path $scratch 'previous'
    if ($migrate) {
        [IO.Directory]::CreateDirectory($LegacyBackupRoot) | Out-Null
        $previous = Join-Path $LegacyBackupRoot ([Guid]::NewGuid().ToString('N'))
    }
    $can_remove_scratch = $true
    try {
        if ($scenes.Count -eq 0 -and ($cooked_levels.Count -or $binary_levels.Count)) {
            $loose = Join-Path $scratch 'loose'
            Write-PackageData $loose
            [IO.Directory]::CreateDirectory($staging) | Out-Null
            $flags = @()
            if ($Encrypt) { $flags += '--encrypt' }
            & $TextureCooker --pack $loose (Join-Path $staging 'content.pak') @flags
            if ($LASTEXITCODE) { throw 'Cannot build content.pak. Encryption requires BOREAL_PAK_KEY_FILE (32 bytes).' }
            [IO.File]::WriteAllText((Join-Path $staging '.pak-required'), 'BPAK')
            if ($EnvironmentOverride) {
                # Check the adapted scene and its entire dependency set before replacing a working package.
                & $TextureCooker --verify-package-products $staging $source_data --environment $EnvironmentOverride @level_names
            } else {
                & $TextureCooker --verify-package $staging @level_names
            }
            if ($LASTEXITCODE) { throw 'Unable to verify packaged scenes.' }
        } else {
            if ($Encrypt) { throw 'Encryption requires GUIDs for every level.' }
            Write-PackageData $staging
        }
        [IO.Directory]::CreateDirectory($staging_config) | Out-Null
        Write-PackageJson (Join-Path $staging_config 'settings.json') $settings
        Copy-Item -LiteralPath $input_path -Destination $staging_config
        [IO.File]::WriteAllText((Join-Path $staging_config $marker), "Boreal Deploy Project")
        [IO.File]::WriteAllText((Join-Path $staging $marker), "Boreal Deploy Project")
        if ([IO.Directory]::Exists($output_data)) {
            Move-DeployDirectory $output_data $previous
            $can_remove_scratch = $false
        }
        $published_data = $false
        try {
            if ([IO.Directory]::Exists($output_config)) {
                Move-DeployDirectory $output_config $previous_config
                $can_remove_scratch = $false
            }
            Move-DeployDirectory $staging $output_data
            $published_data = $true
            Move-DeployDirectory $staging_config $output_config
            $can_remove_scratch = $true
            if ($migrate) { Write-Output "Preserved old Deploy data in $previous" }
        } catch {
            if ($published_data) { Move-DeployDirectory $output_data $staging }
            if ([IO.Directory]::Exists($previous_config)) { Move-DeployDirectory $previous_config $output_config }
            if ([IO.Directory]::Exists($previous)) {
                Move-DeployDirectory $previous $output_data
            }
            $can_remove_scratch = $true
            throw
        }
    } finally {
        if ($can_remove_scratch) {
            Remove-Item -LiteralPath $scratch -Recurse -Force
        }
    }
}

try {
    $project_dir = [IO.Path]::GetFullPath($ProjectRoot)
    $output_data = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) 'data'
    $output_config = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) 'config'
    $config_dir = Join-Path $project_dir 'config'
    if (!(Test-Path -LiteralPath (Join-Path $config_dir 'settings.json'))) { $config_dir = Join-Path $project_dir 'data' }
    $settings_path = Join-Path $config_dir 'settings.json'
    Require-File $settings_path 'settings file'
    Require-File $TextureCooker 'texture cooker'
    $settings = Read-JsonFile $settings_path
    $engine_settings = [ordered]@{}
    foreach ($entry in $settings.engine) {
        foreach ($property in $entry.PSObject.Properties) {
            # Match the first entry read by the engine and updated by the editor.
            if (!$engine_settings.Contains($property.Name)) {
                $engine_settings[$property.Name] = $property.Value
            }
        }
    }
    if (-not $SceneName) {
        $SceneName = $engine_settings.default_scene_name
    }
    if (-not $SceneName -or $SceneName -notmatch '\A[\p{L}\p{N}_-][\p{L}\p{N} _-]*\z' -or $SceneName.EndsWith(' ')) {
        throw "Invalid Deploy scene name: '$SceneName'"
    }

    $level_names = @(if ($SceneList) { $SceneList.Split('|') | Select-Object -Unique } else { $SceneName })
    if ($SceneName -notin $level_names) {
        throw "Startup level '$SceneName' is missing from the Deploy selection."
    }

    $source_data = Join-Path $project_dir $engine_settings.data_root_path
    $package_files = @{}
    $binary_levels = [Collections.Generic.List[string]]::new()
    $cooked_levels = [Collections.Generic.List[string]]::new()
    $scenes = @{}
    foreach ($name in $level_names) {
        if ($name -notmatch '\A[\p{L}\p{N}_-][\p{L}\p{N} _-]*\z' -or $name.EndsWith(' ')) {
            throw "Invalid Deploy level name: '$name'"
        }
        Get-LevelForPackage $name
    }

    $input_name = $engine_settings.input_config_name
    if (-not $input_name) {
        $input_name = 'input'
    }
    if ($input_name -eq 'settings' -or $input_name -ne [IO.Path]::GetFileName($input_name)) {
        throw "Invalid input configuration name: '$input_name'"
    }
    $input_path = Join-Path $config_dir "$input_name.json"
    if (![IO.File]::Exists($input_path)) { $input_path = Join-Path $source_data "$input_name.json" }
    Require-File $input_path 'input configuration'

    $engine_settings.data_root_path = 'data'
    $engine_settings.default_scene_name = $SceneName
    $engine_settings.input_config_name = $input_name
    $settings | Add-Member -NotePropertyName engine -NotePropertyValue $engine_settings -Force
    Replace-PackageData
    Write-Output "Staged Deploy levels '$($level_names -join ', ')' in '$output_data'. Startup level: '$SceneName'."
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
