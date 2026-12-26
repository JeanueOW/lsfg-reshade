[CmdletBinding()]
param(
    [string[]]$Api = @('d3d11'),
    [ValidateSet('x64','x86')][string]$Arch = 'x64',
    [hashtable[]]$Cases,
    [string]$Addon,
    [switch]$Bare,
    [switch]$DebugBuild,
    [ValidateRange(1,13)][int]$Seconds = 5,
    [ValidateRange(1,240)][double]$Fps = 60,
    [string]$Size = '1280x540',
    [int]$Gutter = 448,
    [string]$Script,
    [double]$Multiplier = 1,
    [double]$TargetFps = 0,
    [switch]$AllowGenerated,
    [switch]$Trace,
    [switch]$Switching,
    [string]$Actions,
    [hashtable]$Config = @{},
    [string[]]$ProbeArgs = @()
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = if ($DebugBuild) { 'debug' } else { 'release' }
$bin = Join-Path $root "build/apps-$Arch-$build"
if (!$Cases) { $Cases = @($Api | ForEach-Object { @{ Api=$_ } }) }
$results = Join-Path $root ("sandbox/results/{0:yyyyMMdd-HHmmss-fff}-$PID" -f (Get-Date))
$defaults = @{
    Api='d3d11'; Bare=$Bare.IsPresent; Addon=$Addon; Dll="$root/.deps/Lossless.dll"; Script=$Script; Fps=$Fps; Seconds=$Seconds
    Size=$Size; Gutter=$Gutter; Multiplier=$Multiplier; TargetFps=$TargetFps
    ExpectedLog=''; Switching=$Switching.IsPresent; Trace=$Trace.IsPresent; Actions=$Actions; AllowGenerated=$AllowGenerated.IsPresent; Config=$Config; ProbeArgs=$ProbeArgs; Hdr=$false
}
# Concurrent probes disturb each other's frame rate, so agents take turns.
$turn = [Threading.Mutex]::new($false, 'Global\LsfgProbe')
$index = 0
$rows = foreach ($case in $Cases) {
    $index++
    try { $null = $turn.WaitOne() } catch [Threading.AbandonedMutexException] {}
    $c = $defaults.Clone()
    $saved = @{}
    $status = 'FAIL'
    $summary = ''
    $dir = Join-Path $results "$index"
    $null = New-Item -ItemType Directory -Path $dir -Force
    try {
        foreach ($key in $case.Keys) {
            if (!$c.ContainsKey($key)) { throw "Unknown case key $key" }
            $c[$key]=$case[$key]
        }
        $c.Api = $c.Api.ToLowerInvariant()
        $addonPath = $c.Addon
        if (!$c.Bare -and !$addonPath) {
            $ext = if ($Arch -eq 'x64') { 64 } else { 32 }
            $addonPath = Join-Path $bin "null_addon.addon$ext"
        }
        $rate = if ($c.TargetFps) { $c.TargetFps } else { $c.Multiplier*$c.Fps }
        if ($rate -gt 240) { throw 'Expected rate exceeds 240 Hz' }
        $box = & "$PSScriptRoot/make_sandbox.ps1" -Api $c.Api -Arch $Arch -Bin $bin -Bare:([bool]$c.Bare) -Addon $addonPath -Dll $c.Dll -Config $c.Config
        if ($c.Trace) { $box.Environment.LSFG_RESHADE_TRACE = "$dir/trace.csv" }
        if ($c.Actions) { $box.Environment.LSFG_RESHADE_TEST = $c.Actions }
        foreach ($key in $box.Environment.Keys) {
            $saved[$key]=[Environment]::GetEnvironmentVariable($key,'Process')
            [Environment]::SetEnvironmentVariable($key,$box.Environment[$key],'Process')
        }
        $verify = @('--log',"$dir/verify.csv",'--fps',$c.Fps,'--gutter',$c.Gutter)
        if ($c.Switching) { $verify += '--switching' }
        if ($c.AllowGenerated) { $verify += '--allow-generated' }
        if ($c.Hdr -or $c.ProbeArgs -contains 'hdr10' -or $c.ProbeArgs -contains 'scrgb') { $verify += '--hdr' }
        if ($c.TargetFps) { $verify += @('--target-fps',$c.TargetFps) }
        else { $verify += @('--multiplier',$c.Multiplier) }
        $probe = @('--api',$c.Api,'--size',$c.Size,'--gutter',$c.Gutter,'--seconds',$c.Seconds,'--fps',$c.Fps,'--log',"$dir/probe.csv")
        if ($c.Script) {
            $probe += @('--script',$c.Script)
            $verify += '--variable'
            if (!$c.Bare -and $c.Script -in 'resize','recreate','minimize','fullscreen') {
                $probe += @('--top','96')
                $verify += @('--top','96')
            }
        }
        if (!$c.Bare) { $probe += @('--warmup','5.3') }
        $probe += $c.ProbeArgs
        $lines = & "$bin/fgverify.exe" @verify --launch "$($box.Directory)/fgprobe.exe" @probe 2>&1
        $code = $LASTEXITCODE
        $summary = $lines -join ' '
        if (!$c.Bare) {
            Copy-Item -LiteralPath "$($box.Directory)/ReShade.log" -Destination $dir
            $log = Get-Content -LiteralPath "$dir/ReShade.log" -Raw
            if ($log -notmatch "Initializing crosire's ReShade version '6\.9\.1" -or $log -notmatch 'Registered add-on') { throw 'Missing ReShade/add-on registration' }
            if ($c.ExpectedLog -and !$log.Contains($c.ExpectedLog)) { throw "Missing log entry '$($c.ExpectedLog)'" }
            if ($log -match 'LSFG Engine debug layer warning') { throw 'Engine debug layer warning' }
            if (!$c.Addon -and $log -notmatch 'null_addon initialized') { throw 'Missing null_addon log message' }
        }
        if ($code) { throw "Verifier exit $code" }
        if ($c.Switching) {
            if (!$c.Trace -or !$c.Actions) { throw 'Switching requires Trace and Actions' }
            $traceRows = @(Import-Csv "$dir/trace.csv")
            $present = @($traceRows | Where-Object type -in 'direct','real','generated')
            $gaps = for ($j=1; $j -lt $present.Count; $j++) {
                [double]$present[$j].actual_ms - [double]$present[$j-1].actual_ms
            }
            $max = ($gaps | Select-Object -Skip 100 | Measure-Object -Maximum).Maximum
            $summary += " max_gap_ms=$max"
            if ($max -gt 2000/$c.Fps -or $traceRows.type -contains 'expired') { throw 'Switching gap or expired frame' }
            $arrived = @($traceRows | Where-Object type -eq 'arrival').Count
            if (@($present | Where-Object type -ne 'generated').Count -ne $arrived) { throw 'Frame not presented' }
            foreach ($event in ($c.Actions -split ';')) {
                if ($event -match '^[0-9.]+:(.+)$' -and !$log.Contains("Test action $($Matches[1])")) { throw 'Missing test action' }
            }
        }
        $frames = @(Import-Csv -LiteralPath "$dir/probe.csv")
        $seen = @(Import-Csv -LiteralPath "$dir/verify.csv" | Where-Object kind -eq 'real')
        $strict = !$c.TargetFps -and !$c.Switching -and [Math]::Floor($c.Multiplier) -eq $c.Multiplier
        $hidden = if ($summary -match 'hidden=(\d+)') { [int]$Matches[1] } else { 0 }
        if (!$frames.Count -or ($strict -and $frames.Count -ne $seen.Count + $hidden)) { throw "Captured $($seen.Count) of $($frames.Count) frames" }
        for ($i=0; $i -lt $frames.Count; $i++) {
            $f=$frames[$i]
            if ([int]$f.frame -ne ($i+1) -or [long]$f.start_qpc -gt [long]$f.before_present_qpc -or [long]$f.before_present_qpc -gt [long]$f.after_present_qpc) {
                throw "Invalid frame log at row $i"
            }
        }
        $status='PASS'
    } catch {
        $summary = "$($_.Exception.Message) $summary"
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key,$saved[$key],'Process') }
        $turn.ReleaseMutex()
    }
    [IO.File]::WriteAllText("$dir/summary.txt",$summary)
    [pscustomobject]@{ Case=$index; Api=$c.Api; Script=$c.Script; Result=$status; Summary=$summary }
}
$rows | Export-Csv -Path "$results/matrix.csv" -NoTypeInformation -Encoding utf8
$rows | Format-Table -AutoSize -Wrap | Out-String -Width 260 | Write-Output
Write-Output "Results $results"
if ($rows.Result -contains 'FAIL') { exit 1 }
exit 0
