param(
    [Parameter(Mandatory = $true)]
    [string]$KernelDirectory
)

$ErrorActionPreference = 'Stop'
$stack = '    uint sbegin = STACK_SIZE * gidx;'
$ray_limit = '    float  ray_maxt = g_rays[gidx].max_t;'
$skip_inactive = @'
    // Boreal encodes inactive rays with a nonpositive maximum distance.
    float ray_maxt = g_rays[gidx].max_t;
    if (ray_maxt <= 0.0f)
    {
        g_hits[gidx].inst_id = INVALID_NODE;
        return;
    }

'@

foreach ($name in @('intersector.hlsl', 'top_level_intersector.hlsl')) {
    $path = Join-Path $KernelDirectory $name
    $source = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $path).Path)
    $newline = if ($source.Contains("`r`n")) { "`r`n" } else { "`n" }
    $guard = ($skip_inactive -replace '\r?\n', $newline) + $newline
    if ($source.Contains($guard + $stack)) {
        continue
    }

    $stack_offset = $source.IndexOf($stack, [StringComparison]::Ordinal)
    $load = $ray_limit + $newline
    $load_offset = $source.IndexOf($load, [StringComparison]::Ordinal)
    if ($stack_offset -lt 0 -or $load_offset -le $stack_offset -or
        $stack_offset -ne $source.LastIndexOf($stack, [StringComparison]::Ordinal) -or
        $load_offset -ne $source.LastIndexOf($load, [StringComparison]::Ordinal)) {
        throw "Unexpected Radeon Rays traversal source: $path"
    }
    $patched = $source.Remove($load_offset, $load.Length).Insert($stack_offset, $guard)
    [IO.File]::WriteAllText((Resolve-Path -LiteralPath $path).Path, $patched, [Text.UTF8Encoding]::new($false))
}
