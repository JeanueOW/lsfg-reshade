[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('d3d9','d3d9ex','d3d10','d3d11','d3d12','opengl','vulkan')][string]$Api,
    [ValidateSet('x64','x86')][string]$Arch = 'x64',
    [string]$Addon,
    # Goes into the folder of the add-on. Empty leaves it out.
    [string]$Dll = "$PSScriptRoot/../.deps/Lossless.dll",
    [string]$Bin,
    [hashtable]$Config = @{},
    [switch]$Panel,
    [switch]$Bare
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$Bin) { $Bin = Join-Path $root "build/apps-$Arch-release" }
$bits = if ($Arch -eq 'x64') { 64 } else { 32 }
$Api = $Api.ToLowerInvariant()
$mode = if ($Bare) { 'bare' } else { 'reshade' }
$dir = Join-Path $root "sandbox/$Arch-$Api-$mode"
$null = New-Item -Path $dir -ItemType Directory -Force
$utf8 = [Text.UTF8Encoding]::new($false)
$environment = @{ DISABLE_VK_LAYER_reshade_1 = '1'; DISABLE_VK_LAYER_reshade_2 = '1' }
Copy-Item -LiteralPath (Join-Path $Bin 'fgprobe.exe') -Destination $dir -Force
if ($Bare) {
    if ($Addon) { throw 'Bare mode cannot load an add-on' }
    return [pscustomobject]@{ Directory=$dir; Environment=$environment }
}

$cache = Join-Path $root '.deps/reshade'
$null = New-Item -Path $cache -ItemType Directory -Force
$file = 'ReShade_Setup_6.9.1_Addon.exe'
$archive = Join-Path $cache $file
$expected = 'BBC176D567B1C4F68B91F1362FB24F3F607104A494F431D99427C2D819551F5A'
if (!(Test-Path -LiteralPath $archive)) {
    $temp = "$archive.$PID.part"
    try {
        Invoke-WebRequest -Uri "https://reshade.me/downloads/$file" -OutFile $temp -UseBasicParsing -TimeoutSec 60
        if ((Get-FileHash -LiteralPath $temp).Hash -ne $expected) { throw 'Unexpected installer SHA-256' }
        Move-Item -LiteralPath $temp -Destination $archive -Force
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
    }
}
if ((Get-FileHash -LiteralPath $archive).Hash -ne $expected) { throw 'Invalid cached installer SHA-256' }
$null | & 7z.exe e -y "-o$cache" $archive ReShade32.dll ReShade64.dll | Out-Null
if ($LASTEXITCODE) { throw "7-Zip failed with code $LASTEXITCODE" }
$hashes = foreach ($name in $file,'ReShade32.dll','ReShade64.dll') {
    "$((Get-FileHash -LiteralPath (Join-Path $cache $name)).Hash)  $name"
}
[IO.File]::WriteAllLines((Join-Path $cache 'SHA256SUMS'), [string[]]$hashes, $utf8)
$proxy = switch ($Api) {
    'd3d9'   { 'd3d9.dll' }
    'd3d9ex' { 'd3d9.dll' }
    'opengl' { 'opengl32.dll' }
    'vulkan' { "ReShade$bits.dll" }
    default  { 'dxgi.dll' }
}
Copy-Item -LiteralPath (Join-Path $cache "ReShade$bits.dll") -Destination (Join-Path $dir $proxy) -Force
if ($Api -eq 'vulkan') {
    $manifest = @{
        file_format_version='1.0.0'
        layer=@{
            name='VK_LAYER_reshade_test'; type='GLOBAL'; library_path=".\$proxy"
            api_version='1.3.268'; implementation_version='1'; description='Local ReShade test layer'
        }
    } | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText((Join-Path $dir 'layer.json'), $manifest, $utf8)
    $environment.VK_ADD_LAYER_PATH = $dir
    $environment.VK_INSTANCE_LAYERS = 'VK_LAYER_reshade_test'
}
$log = Join-Path $dir 'ReShade.log'
if (Test-Path -LiteralPath $log) { Remove-Item -LiteralPath $log }
$addonDir = Join-Path $dir 'addons'
$null = New-Item -Path $addonDir -ItemType Directory -Force
$dest = Join-Path $addonDir "probe.addon$bits"
if ($Addon) {
    if ([IO.Path]::GetExtension($Addon) -notin ".addon$bits",'.addon','.dll') { throw 'Invalid add-on extension or bitness' }
    Copy-Item -LiteralPath $Addon -Destination $dest -Force
} elseif (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest }
$library = Join-Path $addonDir 'Lossless.dll'
if ($Addon -and $Dll) {
    if (!(Test-Path -LiteralPath $Dll)) { throw 'Copy your own Lossless.dll into .deps first' }
    Copy-Item -LiteralPath $Dll -Destination $library -Force
} elseif (Test-Path -LiteralPath $library) { Remove-Item -LiteralPath $library }
$settings = @{ Enabled=0; Multiplier=1 }
foreach ($key in $Config.Keys) { $settings[$key]=$Config[$key] }
$ini = @(
    '[INSTALL]', 'Logging=1', 'CheckForUpdates=0',
    '[GENERAL]', 'NoReloadOnInit=1', 'NoEffectCache=1', 'IntermediateCachePath=.\cache', 'CheckForUpdates=0',
    '[OVERLAY]', 'TutorialProgress=4', 'ShowFPS=0', 'ShowClock=0',
    '[ADDON]', 'AddonPath=addons',
    '[LSFG]'
)
if ($Panel) {
    # Keep RTSS visible on the left and dock the ReShade tabs on the right.
    $layout = 'Docking=[Docking][Data],DockSpace   ID=0xB0DF600F Window=0xCC18005E Pos=8,,8 Size=1264,,704 Split=X,  DockNode  ID=0x00000001 Parent=0xB0DF600F SizeRef=580,,720 CentralNode=1,  DockNode  ID=0x00000002 Parent=0xB0DF600F SizeRef=684,,720 Selected=0x835628FD'
    $tabs = foreach ($tab in 'home','addons','settings','statistics','log','about','LSFG') {
        "[Window][$tab],Pos=590,,8,Size=682,,704,Collapsed=0,DockId=0x00000002"
    }
    $ini = $ini -replace '^\[OVERLAY\]$', "[STYLE]$([Environment]::NewLine)FontSize=17.000000$([Environment]::NewLine)[OVERLAY]$([Environment]::NewLine)$layout$([Environment]::NewLine)Window=$($tabs -join ',')"
}
foreach ($key in ($settings.Keys | Sort-Object)) { $ini += "$key=$($settings[$key])" }
[IO.File]::WriteAllLines((Join-Path $dir 'ReShade.ini'), [string[]]$ini, $utf8)
[pscustomobject]@{ Directory=$dir; Environment=$environment }
