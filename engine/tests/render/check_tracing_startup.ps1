# Run the real renderer with one failed DXR pipeline at a time in a private shader tree.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Check,
    [string]$RuntimeDirectory = "$PSScriptRoot/../../../samples/borealshowcase/build/bin/x64/Release"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = (Get-Item -LiteralPath "$PSScriptRoot/../../..").FullName
$data = "$root/samples/borealshowcase/data"
$app = Get-Item -LiteralPath $Check
if ($app.PSIsContainer -or $app.Extension -ne '.exe') { throw 'Expected a tracingcachecheck executable.' }
$directory = "$root/engine/build/checks/tracing-startup/$([guid]::NewGuid().ToString('N'))"
$directory = (New-Item -ItemType Directory -Path $directory).FullName
Write-Host "Staging the startup checks in $directory"
Copy-Item -LiteralPath $app.FullName -Destination "$directory/check.exe"
foreach ($item in 'assimp.dll','boreal-radeonrays.dll','radeonrays-kernels','NRD.dll','WinPixEventRuntime.dll','dxcompiler.dll','dxil.dll') {
    Copy-Item -LiteralPath (Join-Path $RuntimeDirectory $item) -Destination $directory -Recurse
}
Copy-Item -LiteralPath "$root/engine/shaders" -Destination $directory -Recurse

function Invoke-StartupCase([string]$Name, [string]$Mode, [string]$Message, [bool]$Success) {
    $out = "$directory/$Name-out.log"
    $err = "$directory/$Name-err.log"
    # An empty mode removes the override from the child. Keep the parent process unchanged.
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = "$directory/check.exe"
    $start.Arguments = '"{0}" --switches --cpu-validation' -f $data
    $start.WorkingDirectory = $directory
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.EnvironmentVariables.Remove('BOREAL_RAY_TRACING')
    if ($Mode) { $start.EnvironmentVariables['BOREAL_RAY_TRACING'] = $Mode }
    $start.EnvironmentVariables['BOREAL_PSO_CACHE'] = 'off'
    $start.EnvironmentVariables['BOREAL_SHADER_CACHE_DIR'] = "$directory/cache"
    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        [IO.File]::WriteAllText($out, $stdout.Result)
        [IO.File]::WriteAllText($err, $stderr.Result)
        $frames = [regex]::Matches($stdout.Result, '(?m)^Frame [0-9]+,').Count
        if ([regex]::Matches($stderr.Result, [regex]::Escape($Message)).Count -ne 1) {
            throw "Expected one '$Message' in $err"
        }
        if ($Success) {
            if ($process.ExitCode -ne 0 -or $frames -ne 38 -or !$stdout.Result.Contains('PASS tracing caches')) {
                throw "Expected 38 completed frames in $out"
            }
        }
        elseif ($process.ExitCode -eq 0 -or $frames -ne 0 -or $stderr.Result.Contains('using Radeon Rays.')) {
            throw "Expected rejection before rendering in $err"
        }
    }
    finally { $process.Dispose() }
    Write-Host "PASS $Name ($frames frames)"
}

Invoke-StartupCase 'default' '' 'Requested Auto, using DXR.' $true
Invoke-StartupCase 'strict' 'dxr' 'Requested DXR, using DXR.' $true
Invoke-StartupCase 'software' 'software' 'Requested Software, using Radeon Rays.' $true
Invoke-StartupCase 'invalid' 'DXR' 'Invalid BOREAL_RAY_TRACING.' $false

$trace = 'raytracing/traversal/dxr_trace.hlsl'
$update = 'raytracing/bvh/radeon_surface_update.hlsl'
$failure = '#error BOREAL_TEST_UNAVAILABLE_DXR_PIPELINE'
foreach ($stage in 'visibility','closest-hit','surface update') {
    $name = $stage.Replace(' ', '-')
    $file = if ($stage -eq 'surface update') { $update } else { $trace }
    $source = "$directory/shaders/$file"
    $original = [IO.File]::ReadAllBytes($source)
    $prefix = switch ($stage) {
        'visibility' { "#ifdef RAY_TRACE_ANY`r`n${failure}`r`n#endif`r`n" }
        'closest-hit' { "#ifndef RAY_TRACE_ANY`r`n${failure}`r`n#endif`r`n" }
        default { "${failure}`r`n" }
    }
    $bytes = [Text.Encoding]::ASCII.GetBytes($prefix)
    try {
        [IO.File]::WriteAllBytes($source, [byte[]]($bytes + $original))
        $reason = "DXR $stage pipeline creation failed."
        Invoke-StartupCase "$name-auto" '' "Requested Auto, using Radeon Rays. $reason" $true
        Invoke-StartupCase "$name-strict" 'dxr' "Requested DXR, no backend available. $reason" $false
    }
    finally { [IO.File]::WriteAllBytes($source, $original) }
}
Invoke-StartupCase 'restored' '' 'Requested Auto, using DXR.' $true
