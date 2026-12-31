# Summarize displayed intervals in a PresentMon --v1_metrics --qpc_time capture.
[CmdletBinding()]
param(
    [Parameter(Mandatory, Position = 0)][string]$Capture,
    [string[]]$QpcRange,
    [switch]$CheckUncapped
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$culture = [Globalization.CultureInfo]::InvariantCulture

# Limit statistics to disjoint windows of steady motion. Include both endpoint ticks.
$ranges = @()
foreach ($pair in $QpcRange) {
    if ($pair -notmatch '^(\d+)-(\d+)$') { throw "Expected a first-last QPC pair, got '$pair'." }
    $first = [long]$Matches[1]
    $last = [long]$Matches[2]
    if ($first -ge $last -or ($ranges.Count -and $first -le $ranges[-1].Last)) {
        throw 'QPC ranges must be ordered and disjoint.'
    }
    $ranges += @{ First = $first; Last = $last }
}
if (!$ranges.Count) { $ranges = @(@{ First = 0L; Last = [long]::MaxValue }) }

$frames = @(Import-Csv -LiteralPath $Capture -Encoding UTF8)
if (!$frames.Count) { throw 'Empty presentation capture.' }
$displayed = [Collections.Generic.List[double]]::new()
$durations = [Collections.Generic.List[double]]::new()
$window = [Collections.Generic.Queue[double]]::new()
$maxWindow = 0.0
$windowSum = 0.0
$dropCount = 0
$block = 0
$chain = $null
$previous = 0L
$firstPresent = $true
$over = 0
$over40 = 0
$budget = 1000.0 / 30
foreach ($frame in $frames) {
    $qpc = [long]::Parse($frame.QPCTime, $culture)
    $prior = $previous
    if ($qpc -le $previous) { throw "Unordered QPC at $qpc." }
    $previous = $qpc
    if ($qpc -gt $ranges[$block].Last) {
        if ($prior -ne $ranges[$block].Last) { throw "Missing last Present of block $block." }
        if ($durations.Count -le $block) { throw "No displayed intervals in block $block." }
        ++$block
        if ($block -eq $ranges.Count) { break }
        $firstPresent = $true
        $window.Clear()
        $windowSum = 0.0
        if ($qpc -gt $ranges[$block].Last) { throw "Missing block $block." }
    }
    if ($qpc -lt $ranges[$block].First) { continue }

    if ($firstPresent -and $QpcRange -and $qpc -ne $ranges[$block].First) {
        throw "Missing first Present of block $block."
    }
    $firstPresent = $false
    $identity = "$($frame.ProcessID)/$($frame.SwapChainAddress)"
    if ($frame.Runtime -cne 'DXGI' -or $frame.SyncInterval -cne '1' -or
        $identity -notmatch '^[1-9]\d*/0x[0-9a-f]+$' -or ($chain -and $chain -cne $identity)) {
        throw "Expected a single DXGI swap chain with VSync interval 1 at $qpc."
    }
    $chain = $identity
    if ($frame.Dropped -ceq '1') {
        ++$dropCount
        continue
    }
    if ($frame.Dropped -cne '0') { throw "Invalid Dropped value at $qpc." }

    $ms = [double]::Parse($frame.msBetweenDisplayChange, [Globalization.NumberStyles]::Float, $culture)
    if (!($ms -gt 0) -or [double]::IsInfinity($ms) -or [double]::IsNaN($ms)) {
        throw "Invalid display duration at $qpc."
    }
    $displayed.Add($ms)
    if ($durations.Count -eq $block) { $durations.Add(0.0) }
    $durations[$block] += $ms
    if ($ms -gt $budget) { ++$over }
    if ($ms -gt 40) { ++$over40 }
    $window.Enqueue($ms)
    $windowSum += $ms
    if ($window.Count -gt 30) { $windowSum -= $window.Dequeue() }
    if ($window.Count -eq 30) { $maxWindow = [math]::Max($maxWindow, $windowSum) }
}
if ($durations.Count -ne $ranges.Count -or ($QpcRange -and $previous -lt $ranges[-1].Last)) {
    throw 'Incomplete motion blocks in capture.'
}

$displayed.Sort()
$count = $displayed.Count
$elapsed = ($durations | Measure-Object -Sum).Sum
$fps = $count * 1000.0 / $elapsed
$p95 = $displayed[[math]::Ceiling($count * 95 / 100) - 1]
[pscustomobject]@{
    SwapChain = $chain
    Blocks = $durations.Count
    Displayed = $count
    Dropped = $dropCount
    Seconds = $elapsed / 1000.0
    DisplayedFps = $fps
    MedianMs = $displayed[[math]::Ceiling($count / 2) - 1]
    P95Ms = $p95
    P99Ms = $displayed[[math]::Ceiling($count * 99 / 100) - 1]
    MaxMs = $displayed[$count - 1]
    OverBudget = $over
    Over40Ms = $over40
    Slowest30Fps = if ($maxWindow -gt 0) { 30000.0 / $maxWindow }
}

if ($CheckUncapped -and ($elapsed -lt 60000 -or $fps -lt 30 -or $p95 -gt $budget)) {
    throw 'The uncapped test needs 60 displayed seconds, at least 30 FPS and p95 within 1000/30 ms.'
}
