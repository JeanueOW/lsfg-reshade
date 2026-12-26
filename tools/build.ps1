param(
    [Parameter(Mandatory)]
    [ValidateSet('x64-debug','x64-release','x86-debug','x86-release')]
    [string] $Preset,
    [string[]] $Target,
    # Build a subset of the capture backends in build/<Folder>, isolated from
    # work in progress on the others.
    [string[]] $Apis,
    [string] $Folder,
    # Build the test programs instead.
    [switch] $Apps
)
if ([bool]$Apis -ne [bool]$Folder) { throw '-Apis and -Folder go together' }
$ErrorActionPreference = 'Stop'
$Preset = $Preset.ToLowerInvariant()
$arch = if ($Preset.StartsWith('x86')) { 'amd64_x86' } else { '64' }
$vs = $env:VSINSTALLDIR
if (!$vs) {
    $locator = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $locator) {
        $found = & $locator -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -eq 0 -and $found) { $vs = $found }
    }
}
if (!$vs) { throw 'Install the Visual Studio C++ desktop workload or set VSINSTALLDIR to your Visual Studio installation.' }
$batch = Join-Path $vs "VC\Auxiliary\Build\vcvars$arch.bat"
if (!(Test-Path -LiteralPath $batch)) { throw "MSVC initialization script missing: $batch" }
Push-Location (Join-Path $PSScriptRoot $(if ($Apps) { '../tests/apps' } else { '..' }))
$original = @{}
$originalEncoding = [Console]::OutputEncoding
$originalInput = [Console]::InputEncoding
try {
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    [Console]::InputEncoding = [Text.UTF8Encoding]::new($false)
    $variables = & cmd.exe /d /s /c "call ""$batch"" >nul && set"
    if ($LASTEXITCODE) { throw 'vcvars failed' }
    foreach ($line in $variables) {
        if ($line -match '^([^=]+)=(.*)$') {
            $name = $Matches[1]
            $value = $Matches[2]
            $old = [Environment]::GetEnvironmentVariable($name)
            if ($old -cne $value) {
                $original[$name] = $old
                [Environment]::SetEnvironmentVariable($name, $value)
            }
        }
    }
    $configure = @('--preset', $Preset)
    $options = @('--build', '--preset', $Preset)
    if ($Folder) {
        $configure += '-B', "build/$Folder", "-DLSFG_APIS=$($Apis -join ';')", '-DBUILD_TESTING=OFF'
        $options = @('--build', "build/$Folder")
    }
    cmake @configure
    if ($LASTEXITCODE) { throw 'CMake configure failed' }
    if ($Target) { $options += '--target'; $options += $Target }
    cmake @options
    if ($LASTEXITCODE) { throw 'Build failed' }
} finally {
    foreach ($name in $original.Keys) { [Environment]::SetEnvironmentVariable($name, $original[$name]) }
    [Console]::InputEncoding = $originalInput
    [Console]::OutputEncoding = $originalEncoding
    Pop-Location
}
