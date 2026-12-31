# Verify the PresentMon CSV reader without a display capture.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$reader = Join-Path $PSScriptRoot 'measure_presentation.ps1'

function Read-PresentationSample([string[]]$Rows, [string[]]$Ranges = @(), [switch]$Uncapped) {
    [IO.File]::WriteAllLines($capture, $Rows, [Text.Encoding]::ASCII)
    & $reader -Capture $capture -QpcRange $Ranges -CheckUncapped:$Uncapped
}

function Assert-InvalidPresentation([string]$Case, [string[]]$Rows, [string[]]$Ranges = @(), [switch]$Uncapped) {
    try { $null = Read-PresentationSample $Rows $Ranges -Uncapped:$Uncapped }
    catch {
        if (!$_.ScriptStackTrace.Contains($reader)) { throw }
        return
    }
    throw "Accepted an invalid presentation sample ($Case)."
}

$capture = [IO.Path]::GetTempFileName()
try {
    $rows = @('ProcessID,SwapChainAddress,Runtime,SyncInterval,Dropped,QPCTime,msBetweenDisplayChange')
    $rows += foreach ($i in 1..66) { "103,0xF5C,DXGI,1,0,$i,30.0000" }

    # The first block includes a dropped Present. The hitch at tick 34 lies between blocks.
    $withGap = $rows -replace ',0,12,30\.0000$', ',1,12,NA' -replace ',0,34,30\.0000$', ',0,34,90.0000'
    $result = Read-PresentationSample $withGap @('1-32', '35-66')
    if ($result.Displayed -ne 63 -or $result.Dropped -ne 1 -or $result.Blocks -ne 2 -or $result.MaxMs -ne 30 -or
        [math]::Abs($result.Slowest30Fps - (100 / 3)) -gt 0.00001) { throw 'Incorrect display accounting.' }
    $short = Read-PresentationSample $rows @('1-18', '36-53')
    if ($null -ne $short.Slowest30Fps) { throw 'Combined intervals across disjoint blocks.' }
    $all = Read-PresentationSample $withGap
    if ($all.MaxMs -ne 90 -or $all.P99Ms -ne 90 -or $all.P95Ms -ne 30 -or $all.Over40Ms -ne 1 -or
        $all.OverBudget -ne 1 -or $all.Slowest30Fps -ne 31.25) { throw 'Lost a long frame or miscalculated percentiles.' }

    Assert-InvalidPresentation 'empty' @($rows[0])
    Assert-InvalidPresentation 'short' $rows -Uncapped
    Assert-InvalidPresentation 'overlap' $rows @('1-5', '5-7')
    Assert-InvalidPresentation 'truncated' $rows @('1-5', '7-68')
    Assert-InvalidPresentation 'missing block' $rows @('1-5', '7-9', '68-90')
    Assert-InvalidPresentation 'invalid range' $rows @('no-range')
    Assert-InvalidPresentation 'missing end' $rows[0,1,3,4] @('1-2')
    Assert-InvalidPresentation 'missing start' $rows[0,1,3,4] @('2-3')
    Assert-InvalidPresentation 'unordered' $rows[0,2,1,3]
    Assert-InvalidPresentation 'duplicate' $rows[0,1,1,2]
    foreach ($ms in @('0', '-1', 'NaN', 'Infinity', 'invalid')) {
        Assert-InvalidPresentation "duration $ms" ($rows -replace '30\.0000$', $ms)
    }
    foreach ($field in @('DXGI,0,0', 'DXGI,1,3', 'D3D9,1,0')) {
        Assert-InvalidPresentation $field ($rows -replace 'DXGI,1,0', $field)
    }
    Assert-InvalidPresentation 'all dropped' ($rows -replace 'DXGI,1,0', 'DXGI,1,1')
    Assert-InvalidPresentation 'mixed chains' ($rows -replace 'F5C,DXGI,1,0,2,', 'F5D,DXGI,1,0,2,')
    Assert-InvalidPresentation 'mixed processes' ($rows -replace '103,0xF5C,DXGI,1,0,2,', '105,0xF5C,DXGI,1,0,2,')

    $long = $rows + @(67..2000 | ForEach-Object { "103,0xF5C,DXGI,1,0,$_,30.0000" })
    $ok = Read-PresentationSample $long -Uncapped
    if ($ok.Seconds -ne 60 -or $ok.P95Ms -ne 30) { throw 'Expected a full minute of smooth presentation.' }
    $slow = $long -replace '30\.0000$', '33.3400'
    Assert-InvalidPresentation 'slow mean' $slow -Uncapped
    for ($i = 1890; $i -le 2000; $i++) { $long[$i] = $slow[$i] }
    Assert-InvalidPresentation 'slow p95' $long -Uncapped
    Write-Output 'Presentation reader checks passed.'
}
finally { [IO.File]::Delete($capture) }
