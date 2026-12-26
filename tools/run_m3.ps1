param(
    [Parameter(Mandatory)]
    [ValidateSet('control','rates','blt1','blt2','flip1','flip2','window','fullscreen','timing','faults','switch','color','x86','steam','steam32','ui')]
    [string]$Group
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$arch = if ($Group -in 'x86','steam32') { 'x86' } else { 'x64' }
$bits = if ($arch -eq 'x86') { 32 } else { 64 }
$addon = Join-Path $root "build/$arch-release/lsfg.addon$bits"
$seconds = 5
function New-FixedCase([double]$Factor, [string[]]$Options = @()) {
    @{ AllowGenerated=$true; Multiplier=$Factor; Config=@{Enabled=1;Multiplier=$Factor}; ProbeArgs=$Options }
}
$cases = switch ($Group) {
    'control' {
        $seconds = 9
        @{Bare=$true;Addon='';Trace=$false}
        @{Addon='';Trace=$false}
        @{Config=@{Enabled=0;Multiplier=2}}
        New-FixedCase 2
    }
    'rates' {
        foreach ($m in 3,4,2.5) { New-FixedCase $m }
        foreach ($f in 144,240) { @{AllowGenerated=$true; TargetFps=$f; Config=@{Enabled=1;Mode='adaptive';TargetFps=$f}} }
    }
    { $_ -in 'blt1','blt2','flip1','flip2' } {
        $seconds = 3
        $all = foreach ($swap in 'discard','sequential','flip_seq','flip_discard') {
            $flip = $swap.StartsWith('flip')
            foreach ($n in 1..4) {
                if ($flip -and $n -eq 1) { continue }
                $options = @('--swap',$swap,'--buffers',"$n")
                New-FixedCase 2 $options
                if ($flip) { New-FixedCase 2 ($options + '--waitable') }
            }
        }
        $offset = [array]::IndexOf(@('blt1','blt2','flip1','flip2'),$Group.ToLowerInvariant()) * 5
        $all[$offset..($offset+4)]
    }
    'window' {
        $seconds = 6
        foreach ($scenario in 'resize','recreate','minimize') {
            $case = New-FixedCase 2
            $case.Script = $scenario
            $case
        }
    }
    'fullscreen' {
        $seconds = 6
        $case = New-FixedCase 2
        $case.Script = 'fullscreen'
        $case
    }
    'timing' {
        foreach ($scenario in 'hitch','jitter') {
            $case = New-FixedCase 2
            $case.Script = $scenario
            $case
        }
        New-FixedCase 2 @('--swap','discard','--buffers','1','--format','rgba8_srgb')
        New-FixedCase 2 @('--swap','sequential','--buffers','2','--format','bgra8')
        New-FixedCase 2 @('--buffers','4','--waitable','--vsync','1')
    }
    { $_ -in 'steam','steam32' } {
        $seconds = 3
        # Run separately from faults: these cases require a discoverable Steam installation.
        $case = New-FixedCase 2
        $case.Dll = ''
        $case.ExpectedLog = 'Lossless.dll from Steam installation'
        $case
        $case = New-FixedCase 2
        $case.ExpectedLog = 'Lossless.dll from add-on directory'
        $case
    }
    'faults' {
        $seconds = 3
        # Simulate a PC without Steam. Stale DllPath entries must not bypass discovery.
        @{Dll='';Actions='no_steam';Config=@{DllPath="$root/.deps/Lossless.dll"};ExpectedLog='LSFG Lossless.dll not found'}
        @{Dll=$addon;ExpectedLog='LSFG Lossless.dll lacks LSFG shaders'}
        @{Actions='fail_create';ExpectedLog='LSFG Output creation unavailable'}
        @{Config=@{Presentation='none'};ExpectedLog='LSFG Disabled in the settings'}
        @{Actions='6.2:fail_device';ExpectedLog='LSFG Engine recovered after device loss'}
        @{Actions='1:fail_device;2:fail_device;3:fail_device;4:fail_device';ExpectedLog='LSFG Recovery exhausted, passthrough';Config=@{Enabled=1;Multiplier=2}}
    }
    'switch' {
        $seconds = 9
        $case = New-FixedCase 2
        $case.Switching = $true
        $case.Actions = '6:Enabled=0;7:Enabled=1;8:Algorithm=3;9:Algorithm=3p;10:Multiplier=3;11:FlowScale=75;12:Algorithm=4;13:Multiplier=2'
        $case
    }
    'color' {
        $seconds = 4
        $case = New-FixedCase 2 @('--debug')
        $case.Actions = 'keyed;debug'
        $case.ExpectedLog = 'LSFG Active (keyed mutex)'
        $case
        New-FixedCase 2 @('--msaa','--swap','discard','--buffers','1','--present1')
        foreach ($format in 'rgb10a2','scrgb','hdr10') { New-FixedCase 2 @('--format',$format) }
    }
    'x86' {
        $seconds = 4
        New-FixedCase 2
        $case = New-FixedCase 2 @('--swap','discard','--buffers','1')
        $case.Actions = 'keyed'
        $case
    }
    'ui' {
        $box = & "$PSScriptRoot/make_sandbox.ps1" -Api d3d11 -Addon $addon -Panel -Config @{Enabled=1;Multiplier=2}
        $out = Join-Path $root 'sandbox/results'
        $null = New-Item -ItemType Directory -Path $out -Force
        $saved = $env:LSFG_RESHADE_TEST
        try {
            $env:LSFG_RESHADE_TEST = 'panel'
            foreach ($language in 'zh-CN','en-US') {
                & "$root/build/apps-x64-release/fgverify.exe" --snapshot "$out/ui.$language.png" --gutter 448 --log "$out/ui.csv" --launch "$($box.Directory)/fgprobe.exe" --api d3d11 --seconds 7 --size 1280x720 --gutter 448 --language $language
                if ($LASTEXITCODE) { throw "UI capture failed for $language" }
            }
        } finally { $env:LSFG_RESHADE_TEST = $saved }
        exit 0
    }
}
& "$PSScriptRoot/run_probe.ps1" -Arch $arch -Addon $addon -Trace -Seconds $seconds -Cases $cases
exit $LASTEXITCODE
