# Read-only. The first step without a DONE entry is the current step.
# -Resume can show the last valid state even if the final write was interrupted.
param([switch]$Resume)

$ErrorActionPreference = 'Stop'
$plan = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'PLAN.md') -Encoding UTF8
$log = @(Get-Content -LiteralPath (Join-Path $PSScriptRoot 'LOG.md') -Encoding UTF8 | Where-Object { $_.Trim() })
$steps = @()
$rules = @()
$phase = $null
foreach ($line in $plan) {
    if ($line -match '^## ') { $phase = $line }
    if (-not $phase) { $rules += $line }
    if ($line -match '^\| ([A-Z]\d\d) \| [^|]+ \| [^|]+ \| [^|]+ \|$') {
        $id = $Matches[1]
        if ($id -in $steps.Id) { throw "Duplicate step $id in PLAN.md" }
        $steps += [pscustomobject]@{ Id = $id; Phase = $phase; Text = $line }
    } elseif ($line -match '^\|\s*[A-Z]\d') {
        throw "Invalid step in PLAN.md: $line"
    }
}
if (-not $steps.Count) { throw 'No steps found in PLAN.md' }
$index = 0
$last = $null
$inTable = $false
for ($i = 0; $i -lt $log.Count; $i++) {
    $line = $log[$i]
    if ($line -match '^\| ID \|') { $inTable = $true; continue }
    if (-not $inTable -or $line -match '^\| ---') { continue }
    if ($line -notmatch '^\| ([A-Z]\d\d) \| (DONE|WIP|BLOCKED) \| [^|]+ \| [^|]+ \| [^|]+ \|$') {
        if ($Resume -and $i -eq $log.Count - 1 -and $index -lt $steps.Count) {
            Write-Warning "Incomplete LOG.md row. Verify files and repair this row before continuing: $line"
            break
        }
        throw "Check the last saved row in LOG.md: $line"
    }
    if ($index -ge $steps.Count -or $Matches[1] -ne $steps[$index].Id) {
        throw "Out-of-order entry in LOG.md: $line"
    }
    $last = $line
    if ($Matches[2] -eq 'DONE') { $index++ }
}
if (-not $inTable) { throw 'Missing journal table in LOG.md' }
if ($last) { "LOG.md  $last" }
"DONE  $index / $($steps.Count)"
if ($index -eq $steps.Count) { 'END'; return }
$steps[$index].Phase
$steps[$index].Text
$currentId = $steps[$index].Id
$coverage = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'COVERAGE.md') -Encoding UTF8
$tests = $coverage -match "^\| [^|]*\b$currentId\b[^|]*\|"
if ($tests) { 'COVERAGE.md'; $tests }
''
$rules
