param([ValidateSet('x64','x86')][string]$Arch = 'x64', [hashtable]$Config = @{})
$ErrorActionPreference = 'Stop'
$bits = if ($Arch -eq 'x64') {64} else {32}
$root = Split-Path $PSScriptRoot -Parent
$measure = foreach ($name in 'null_addon','lsfg') {
    $module = if ($name -eq 'lsfg') { "build/$Arch-release/lsfg.addon$bits" } else { "build/apps-$Arch-release/null_addon.addon$bits" }
    $box = & "$PSScriptRoot/make_sandbox.ps1" -Api d3d11 -Arch $Arch -Addon (Join-Path $root $module) -Config $Config
    $path = Join-Path $root "sandbox/results/lifetime-$Arch-$name"
    $null = New-Item -ItemType Directory -Path $path -Force
    $rows = & "$($box.Directory)/fgprobe.exe" --api d3d11 --cycles 100 --size 768x360 --gutter 0
    if ($LASTEXITCODE) { throw "Lifetime probe failed for $name" }
    $rows | Set-Content -Encoding utf8 -Path "$path/samples.txt"
    Copy-Item -LiteralPath "$($box.Directory)/ReShade.log" -Destination $path
    $log = Get-Content "$path/ReShade.log" -Raw
    if ($log -notmatch 'Registered add-on' -or ($name -eq 'lsfg' -and ([regex]::Matches($log,'LSFG Active')).Count -lt 100)) {
        throw 'Lifetime test did not exercise the add-on'
    }
    $samples = foreach ($line in $rows) {
        if ($line -match '^cycle=(\d+) handles=(\d+) gdi=(\d+) user=(\d+) local=(\d+)') {
            [pscustomobject]@{ Name=$name; Cycle=[int]$Matches[1]; Handles=[int]$Matches[2]; GDI=[int]$Matches[3]; USER=[int]$Matches[4]; Local=[long]$Matches[5] }
        }
    }
    if ($samples[0].Cycle -ne 0 -or $samples[-1].Cycle -ne 100) { throw 'Incomplete lifetime test' }
    $samples
}
$measure | Format-Table -AutoSize
foreach ($key in 'Handles','GDI','USER','Local') {
    $a = @($measure | Where-Object Name -eq 'null_addon')
    $b = @($measure | Where-Object Name -eq 'lsfg')
    $delta = ($b[-1].$key - $b[0].$key) - ($a[-1].$key - $a[0].$key)
    Write-Output "$key excess = $delta"
    if ($delta -gt 0) { $failed = $true }
}
if ($failed) { exit 1 }
