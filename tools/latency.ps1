# Tracks the frames of a test program to display events (PresentMon) or to the compositor
# (WGC, also for the external Lossless Scaling window). See tools/latency_summary.py.
#
# A case is <kind><multiplier>-<load>, such as bare-light, ls2-light, takeover4-full or overlay2-full.
#   light  57 FPS, so that the phase to the refresh of the display varies, and half of the GPU in use
#   cap40, cap90  use the light workload at two other base frame limits
#   full   no frame limit. The game alone would reach 60 FPS with the GPU at its limit
# takeover2-full-q0g1 changes the queue target and the GPU queue of the add-on, ls2-full-dxgi1m3 the
# capture API, the queue target and the maximum frame latency of Lossless Scaling.
#
# The test window covers the screen and has to keep the focus. Allow the capture duration plus
# 6 to 9 seconds per case and round. For ls cases Lossless Scaling is started with temporary
# profiles that only match copies of the test program. Its settings file is restored byte for byte
# when it has closed.
param(
    [switch]$CompareLS,       # paired standalone/add-on matrix, 31 windows per round
    [string[]]$Cases = @('bare-light', 'takeover2-light-q0g0', 'takeover2-light-q1g1',
        'takeover4-light-q0g0', 'takeover4-light-q1g1', 'bare-full',
        'takeover2-full-q0g0', 'takeover2-full-q1g1', 'takeover4-full-q0g0', 'takeover4-full-q1g1'),
    [ValidateRange(1, 20)][int]$Rounds = 1,
    [ValidateRange(1, 13)][int]$Seconds = 5,
    [ValidateSet('d3d11', 'd3d12')][string]$Api = 'd3d11',
    [ValidateScript({ $_ -eq 0 -or ($_ -ge 25 -and $_ -le 100) })][int]$FlowScale = 75, # 0 = add-on automatic
    [ValidateRange(0.001, 1000000)][double]$GpuRate, # reuse the calibration of a separate series
    [string]$PresentMon,      # optional path to PresentMon console 2.3.1, instead of WGC
    [string]$LosslessScaling, # the folder it is installed in, only needed for its cases
    [string]$Results          # adds rounds to earlier results
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bin = "$root/build/apps-x64-release"
$work = "$root/sandbox/latency"
$stopMarker = "$work/stop-after-round"
if (Test-Path -LiteralPath $stopMarker) { throw "Remove $stopMarker to start a new measurement" }
$settings = Join-Path $env:LOCALAPPDATA 'Lossless Scaling/Settings.xml'
$marker = 'LsfgLatencyTest'
if ($CompareLS) {
    if ($PSBoundParameters.ContainsKey('Cases')) { throw 'Use -CompareLS or -Cases, not both' }
    $Cases = foreach ($load in 'light','full','cap40','cap90') {
        "bare-$load"
        $factors = switch ($load) { 'cap40' { 4 } 'cap90' { 2 } default { 3, 2, 4 } }
        foreach ($factor in $factors) {
            "ls$factor-$load-wgc0m3"
            "takeover$factor-$load-q0g0"
            "ls$factor-$load-wgc0m1"
            if ($factor -eq 4) { "ls$factor-$load-wgc0m2" }
        }
    }
}
$pattern = '^(?<kind>bare|ls|takeover|overlay)(?<factor>[234]?)-(?<load>light|full|cap40|cap90)' +
    '(-(?<api>wgc|dxgi)(?<wait>[0-2])m(?<latency>[1-9]))?(-q(?<queue>[0-2])g(?<gpu>[0-3]))?$'
if (!$Cases.Count -or ($Cases | Sort-Object -Unique).Count -ne $Cases.Count) { throw 'Specify unique cases' }
$list = foreach ($name in $Cases) {
    if ($name -notmatch $pattern) { throw "Unknown case $name" }
    $case = @{ Name = $name.ToLowerInvariant(); Kind = $Matches.kind.ToLowerInvariant()
        Factor = $Matches.factor; Load = $Matches.load; Add = @{} }
    if (($case.Kind -eq 'bare' -and $case.Factor) -or ($case.Kind -ne 'bare' -and !$case.Factor) -or
        ($Matches.api -and $case.Kind -ne 'ls') -or
        ($Matches.ContainsKey('queue') -and $case.Kind -notin 'takeover','overlay')) { throw "Invalid case $name" }
    if ($case.Kind -eq 'ls') {
        $case.Api = if ($Matches.api) { $Matches.api.ToUpperInvariant() } else { 'WGC' }
        $case.Wait = if ($Matches.wait) { $Matches.wait } else { '0' }
        $case.Latency = if ($Matches.latency) { $Matches.latency } else { '1' }
        $case.Profile = "ls$($case.Factor)-$($case.Api)$($case.Wait)$($case.Latency)"
    } elseif ($Matches.ContainsKey('queue')) { $case.Add = @{ QueueTarget = $Matches.queue; MaxGpuQueuedFrames = $Matches.gpu } }
    $case
}
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class Desktop {
    delegate bool Proc(IntPtr window, IntPtr arg);
    [DllImport("user32.dll")] static extern bool EnumWindows(Proc proc, IntPtr arg);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int size);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr window, uint message, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool SystemParametersInfoW(uint action, uint a, IntPtr b, uint flags);
    [DllImport("magnification.dll")] static extern bool MagInitialize();
    [DllImport("magnification.dll")] static extern bool MagShowSystemCursor(bool show);
    public static void ShowCursor() { SystemParametersInfoW(0x57, 0, IntPtr.Zero, 0); MagInitialize(); MagShowSystemCursor(true); }
    public static void Close(int process) { PostMessageW(Find(process), 0x10, IntPtr.Zero, IntPtr.Zero); }
    // The settings window of Lossless Scaling, also while it is minimized.
    public static IntPtr Find(int process) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((window, arg) => {
            uint pid; GetWindowThreadProcessId(window, out pid);
            if (pid != process) return true;
            var name = new StringBuilder(256); var title = new StringBuilder(256);
            GetClassNameW(window, name, 256); GetWindowTextW(window, title, 256);
            if (!name.ToString().StartsWith("HwndWrapper[LosslessScaling") || !title.ToString().Contains("Lossless")) return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }
}
'@

function Copy-Probe([string]$name) {
    $null = New-Item -ItemType Directory -Force -Path "$work/$name"
    Copy-Item -LiteralPath "$bin/fgprobe.exe" -Destination "$work/$name" -Force
    (Resolve-Path "$work/$name/fgprobe.exe").Path
}

# Scales the load, so that the game alone reaches 60 FPS. Every case then draws exactly the same.
function Get-Rate {
    $exe = Copy-Probe 'bare'
    $log = "$Results/rate.csv"
    $text = "$(& $exe --api $Api --borderless --gutter 448 --top 480 --fps 0 --cpu-ms 6 --gpu-ms 16 --warmup 2 --seconds 3 --log $log)"
    if ($LASTEXITCODE -or $text -notmatch 'gpu_rate=([0-9.]+)') { throw "Cannot measure the load: $text" }
    $rate = [double]$Matches[1]
    $rows = Import-Csv -LiteralPath $log
    $seconds = ([long]$rows[-1].start_qpc - [long]$rows[0].start_qpc) / [double]$rows[0].qpc_frequency
    $rate * ($rows.Count - 1) / $seconds / 60
}

function Set-Profiles([byte[]]$original) {
    $xml = [Xml.XmlDocument]::new()
    $xml.PreserveWhitespace = $true
    $xml.LoadXml([Text.Encoding]::UTF8.GetString($original).TrimStart([char]0xFEFF))
    $profiles = $xml.SelectSingleNode('/Settings/GameProfiles')
    foreach ($node in $profiles.SelectNodes('Profile/AutoScale')) { $node.InnerText = 'false' }
    foreach ($case in $list | Where-Object Kind -EQ 'ls' | Sort-Object { $_.Profile } -Unique) {
        $new = $profiles.SelectSingleNode('Profile[1]').CloneNode($true)
        $values = [ordered]@{
            Title = "$marker $($case.Profile)"; Path = Copy-Probe $case.Profile; AutoScale = 'true'; AutoScaleDelay = '0'
            ScalingMode = 'Custom'; ScaleFactor = '1'; ResizeBeforeScaling = 'false'; ScalingType = 'Off'
            WindowedMode = 'false'; CropInput = 'false'; VRS = 'false'
            FrameGeneration = 'LSFG4'; LSFG3Mode1 = 'FIXED'; LSFG3Multiplier = $case.Factor; LSFGFlowScale = "$FlowScale"
            SyncMode = 'OFF'; MaxFrameLatency = $case.Latency; QueueTarget = $case.Wait; CaptureApi = $case.Api
            GsyncSupport = 'false'; HdrSupport = 'false'; DrawFps = 'false'; ClipCursor = 'false'; MultiDisplayMode = 'false'
        }
        foreach ($key in $values.Keys) {
            $node = $new.SelectSingleNode($key)
            if (!$node) { $node = $new.InsertAfter($xml.CreateElement($key), $new.SelectSingleNode('Title')) }
            $node.InnerText = $values[$key]
        }
        $null = $profiles.AppendChild($new)
    }
    [IO.File]::WriteAllText($settings, $xml.OuterXml, [Text.UTF8Encoding]::new($false))
}

function Invoke-Case($case, [string]$dir) {
    $null = New-Item -ItemType Directory -Force -Path $dir
    # The banner of ReShade is gone after 5 seconds.
    # Avoid OSDs and popups in either top corner. Apply the very same crop to the reader.
    $probe = @('--api', $Api, '--borderless', '--gutter', '448', '--top', '480', '--warmup', '5.3', '--seconds', $Seconds,
        '--gpu-rate', $rate, '--log', "$dir/probe.csv")
    $probe += if ($case.Load -eq 'full') { '--fps', '0', '--cpu-ms', '6', '--gpu-ms', '16' }
    else {
        $cap = switch ($case.Load) { 'cap40' { 40 } 'cap90' { 90 } default { 57 } }
        '--fps', "$cap", '--cpu-ms', '3', '--gpu-ms', '8'
    }
    $options = @('--log', "$dir/capture.csv", '--gutter', '448', '--top', '480')
    $box = $null
    $saved = @{}
    $monitor = $null
    if ($case.Kind -eq 'ls') {
        $exe = "$work/$($case.Profile)/fgprobe.exe"
        $options += '--external'
    } elseif ($case.Kind -eq 'bare') { $exe = Copy-Probe 'bare' }
    else {
        $config = $case.Add + @{ Enabled = 1; Algorithm = 4; Multiplier = $case.Factor; FlowScale = $FlowScale
            SyncMode = 'off'; MaxFrameLatency = 3; BaseFpsLimit = 0; Presentation = $case.Kind }
        $box = & "$PSScriptRoot/make_sandbox.ps1" -Api $Api -Addon "$root/build/x64-release/lsfg.addon64" -Config $config
        $exe = "$($box.Directory)/fgprobe.exe"
        Copy-Item -LiteralPath "$($box.Directory)/ReShade.ini" -Destination $dir
        if ($PresentMon) { $box.Environment.LSFG_RESHADE_TRACE = "$dir/trace.csv" }
    }
    try {
        if ($box) {
            foreach ($key in $box.Environment.Keys) {
                $saved[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
                [Environment]::SetEnvironmentVariable($key, $box.Environment[$key], 'Process')
            }
        }
        if ($PresentMon) {
            # Use a separate ETW session. Do not collect input or attach to any other application.
            $options = @('--launch-only')
            $arguments = @('--process_name', 'fgprobe.exe', '--qpc_time', '--v1_metrics',
                '--no_track_gpu', '--no_track_input', '--no_console_stats', '--session_name', "LsfgLatency-$PID",
                '--timed', ($Seconds + 9), '--terminate_after_timed', '--terminate_on_proc_exit', '--output_file', "`"$dir/present.csv`"")
            $monitor = Start-Process -FilePath $PresentMon -ArgumentList $arguments -WindowStyle Hidden -PassThru `
                -RedirectStandardOutput "$dir/observer.log" -RedirectStandardError "$dir/observer.err"
            Start-Sleep -Milliseconds 400
            if ($monitor.HasExited) { throw "Cannot start PresentMon. See $dir/observer.err" }
        }
        $lines = & "$bin/fglatency.exe" @options --launch $exe @probe 2>&1
        $code = $LASTEXITCODE
    } finally {
        foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key], 'Process') }
        if ($monitor -and !$monitor.WaitForExit(26000)) { throw 'PresentMon did not finish' }
    }
    if ($monitor -and ($monitor.ExitCode -ne 0 -or !(Test-Path -LiteralPath "$dir/present.csv") -or
        ($box -and !(Test-Path -LiteralPath "$dir/trace.csv")))) {
        $code = 1
        $lines += " Incomplete ETW or add-on trace"
    }
    if ($box) {
        Copy-Item -LiteralPath "$($box.Directory)/ReShade.log" -Destination $dir
        $expected = if ($case.Kind -eq 'overlay') { 'LSFG Active (overlay)' } else { 'LSFG Active (0x00000000)' }
        if (!(Select-String -LiteralPath "$dir/ReShade.log" -SimpleMatch $expected -Quiet)) {
            $lines += " Missing expected output mode $expected"
            $code = 1
        }
    }
    Set-Content -LiteralPath "$dir/recorder.txt" -Value $lines
    if ($code) {
        Rename-Item -LiteralPath $dir -NewName "$(Split-Path $dir -Leaf).failed"
        throw ("{0,-24} FAILED {1}" -f (Split-Path $dir -Leaf), ($lines -join ' | '))
    } else { "{0,-24} ok" -f (Split-Path $dir -Leaf) }
}

$external = $list.Kind -contains 'ls'
if ($external -and !$FlowScale) { throw 'Set a fixed flow scale for standalone LS comparisons' }
if ($PresentMon -and $external) { throw 'Use WGC to identify frames in the external LS window' }
if ($PresentMon) { $PresentMon = (Resolve-Path -LiteralPath $PresentMon).Path }
if ($env:LSFG_RESHADE_TEST -or $env:LSFG_RESHADE_TRACE) { throw 'Clear LSFG test overrides before benchmarking' }
if ($external -and !(Test-Path "$LosslessScaling/LosslessScaling.exe")) { throw 'Pass the folder of Lossless Scaling' }
if (!$Results) { $Results = "$root/sandbox/results/latency-{0:yyyyMMdd-HHmmss}" -f (Get-Date) }
$Results = (New-Item -ItemType Directory -Force -Path $Results).FullName
# Only one test window at a time.
$turn = [Threading.Mutex]::new($false, 'Global\LsfgProbe')
try { $null = $turn.WaitOne() } catch [Threading.AbandonedMutexException] {}
$ls = $original = $null
try {
    if (Get-Process fgprobe -ErrorAction SilentlyContinue) { throw 'Another fgprobe is running' }
    if ($external -and (Get-Process LosslessScaling -ErrorAction SilentlyContinue)) { throw 'Lossless Scaling is already running' }
    if (Test-Path "$Results/rate.txt") {
        $rate = Get-Content -LiteralPath "$Results/rate.txt"
        if ($GpuRate -and $rate -ne $GpuRate.ToString('f4', [cultureinfo]::InvariantCulture)) {
            throw 'Do not change the workload between rounds'
        }
    } else {
        if (!$GpuRate) { $GpuRate = Get-Rate }
        $rate = $GpuRate.ToString('f4', [cultureinfo]::InvariantCulture)
        Set-Content -LiteralPath "$Results/rate.txt" -Value $rate
    }
    $meta = [ordered]@{
        observer = if ($PresentMon) { 'PresentMon' } else { 'WGC' }
        seconds = $Seconds
        gpu_rate = $rate
        probe = (Get-FileHash "$bin/fgprobe.exe").Hash
        launcher = (Get-FileHash "$bin/fglatency.exe").Hash
    }
    if ($CompareLS) {
        $meta.cases = $Cases
        $meta.api = $Api
        $meta.flow_scale = $FlowScale
    }
    if ($PresentMon) { $meta.presentmon = (Get-FileHash $PresentMon).Hash }
    if ($Api -ne 'd3d11') { $meta.api = $Api }
    # Older results used 75% before this option was exposed.
    if ($FlowScale -ne 75) { $meta.flow_scale = $FlowScale }
    if ($list.Kind -contains 'takeover' -or $list.Kind -contains 'overlay') {
        $meta.addon = (Get-FileHash "$root/build/x64-release/lsfg.addon64").Hash
        $meta.library = (Get-FileHash "$root/.deps/Lossless.dll").Hash
    }
    if ($external) {
        $meta.ls = (Get-FileHash "$LosslessScaling/LosslessScaling.exe").Hash
        $meta.ls_library = (Get-FileHash "$LosslessScaling/Lossless.dll").Hash
        if (Test-Path -LiteralPath "$LosslessScaling/dxgi.dll") {
            $meta.external_dxgi = (Get-FileHash "$LosslessScaling/dxgi.dll").Hash
        }
        if ($meta.library -and $meta.library -ne $meta.ls_library) { throw 'Use the same Lossless.dll for both' }
    }
    $manifest = $meta | ConvertTo-Json
    if ((Test-Path "$Results/run.json") -and (Get-Content -Raw "$Results/run.json").Trim() -ne $manifest.Trim()) {
        throw 'Use a new results directory when changing benchmark parameters or binaries'
    }
    Set-Content -LiteralPath "$Results/run.json" -Value $manifest -Encoding utf8
    if ($external) {
        if (Get-Process LosslessScaling -ErrorAction SilentlyContinue) { throw 'Lossless Scaling is already running' }
        $bytes = [IO.File]::ReadAllBytes($settings)
        if ([Text.Encoding]::UTF8.GetString($bytes).Contains($marker)) { throw 'The settings still contain temporary profiles' }
        # Keep a recoverable copy for a crash, outside the data to be shared.
        $null = New-Item -ItemType Directory -Force -Path $work
        $backup = Join-Path $work "Settings-$([guid]::NewGuid()).backup.xml"
        [IO.File]::WriteAllBytes($backup, $bytes)
        $original = $bytes
        Set-Profiles $original
        $ls = Start-Process "$LosslessScaling/LosslessScaling.exe" '-StartMinimized' -WorkingDirectory $LosslessScaling -WindowStyle Hidden -PassThru
        $until = (Get-Date).AddSeconds(15)
        while ([Desktop]::Find($ls.Id) -eq [IntPtr]::Zero) {
            if ($ls.HasExited -or (Get-Date) -gt $until) { throw 'Lossless Scaling did not start' }
            Start-Sleep -Milliseconds 100
        }
        Start-Sleep -Seconds 2
    }
    $done = Get-ChildItem -LiteralPath $Results -Directory | ForEach-Object { [int]($_.Name -replace '\.failed$' -replace '^.*\.') }
    $first = 1 + ($done | Measure-Object -Maximum).Maximum
    for ($round = $first; $round -lt $first + $Rounds; ++$round) {
        # Every other round runs backwards, so that a drift does not favor a case.
        $order = @($list)
        if ($round % 2 -eq 0) { [array]::Reverse($order) }
        foreach ($case in $order) { Invoke-Case $case "$Results/$($case.Name).$round" }
        # Safe stop at a complete round boundary, allowing normal LS shutdown and settings restore.
        if (Test-Path -LiteralPath $stopMarker) {
            Write-Warning "Stopped after round $round. Remove $stopMarker before continuing."
            break
        }
    }
} finally {
    # Lossless Scaling writes its settings when it closes. Ended in any other way, it would leave the
    # system without a mouse cursor.
    try {
        if ($ls -and !$ls.HasExited) {
            [Desktop]::Close($ls.Id)
            if (!$ls.WaitForExit(8000)) {
                Write-Warning 'Lossless Scaling did not close and was ended'
                Stop-Process -Id $ls.Id -Force
                $ls.WaitForExit()
                [Desktop]::ShowCursor()
            }
        }
    } finally {
        try {
            if ($original) {
                [IO.File]::WriteAllBytes($settings, $original)
                if ((Get-FileHash -LiteralPath $settings).Hash -ne (Get-FileHash -LiteralPath $backup).Hash) {
                    throw "Settings restore failed. Original saved at $backup"
                }
                Remove-Item -LiteralPath $backup
                "Settings of Lossless Scaling restored and verified"
            }
        } finally {
            $turn.ReleaseMutex()
            $turn.Dispose()
        }
    }
}
"Results $Results"
