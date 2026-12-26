$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$sdkRoot = $env:VULKAN_SDK
if (!$sdkRoot) { throw 'Install the Vulkan SDK and set VULKAN_SDK to the SDK directory before packaging.' }

function Assert-Addon($path, $machine, $version) {
    $name = Split-Path $path -Leaf
    $bytes = [IO.File]::ReadAllBytes($path)
    $pe = [BitConverter]::ToInt32($bytes, 0x3c)
    if ([BitConverter]::ToUInt32($bytes, $pe) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $pe + 4) -ne $machine) {
        throw "Wrong PE architecture in $name"
    }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($path)
    $file = $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart -join '.'
    $product = $info.ProductMajorPart, $info.ProductMinorPart, $info.ProductBuildPart, $info.ProductPrivatePart -join '.'
    if ($file -ne $version -or $product -ne $version -or $info.FileVersion -ne $version -or
        $info.ProductVersion -ne $version -or $info.OriginalFilename -cne $name -or $info.ProductName -cne 'LSFG' -or
        $info.FileDescription -cne 'Frame generation using your own copy of Lossless Scaling') {
        throw "Unexpected version resource in $name (expected $version)"
    }

    # UTF-16 strings may start at either byte alignment.
    $texts = @(
        [Text.Encoding]::UTF8.GetString($bytes)
        [Text.Encoding]::Unicode.GetString($bytes)
        [Text.Encoding]::Unicode.GetString($bytes, 1, $bytes.Length - 1)
    )
    foreach ($text in $texts) {
        $normalized = $text.Replace('/', '\')
        foreach ($private in $root, $env:USERPROFILE, $env:USERNAME) {
            if ($private -and $normalized.IndexOf($private, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
                throw "Local path or user name found in $name"
            }
        }
    }
}

function Get-Notice($name, $revision, $project, $purpose, $body) {
    if (!$body) { throw "Empty license for $name" }
    "$name ($revision)
https://github.com/$project
$purpose

$body"
}

function Get-DependencyNotice($id, $name, $purpose, $license = 'LICENSE.txt') {
    $pins = Get-Content -Raw -LiteralPath "$root/cmake/Dependencies.cmake"
    if ($pins -notmatch "pinned_archive\($id\s+(\S+)\s+([a-f0-9]{40})") {
        throw "Missing dependency revision for $id"
    }
    $body = [IO.File]::ReadAllText("$root/.deps/$id-src/$license").Trim()
    Get-Notice $name $Matches[2] $Matches[1] $purpose $body
}

# The SDK has no license files for these. The headers name the owners.
function Get-VulkanNotice($name, $purpose, [string[]]$headers) {
    $owners = $headers | ForEach-Object { Get-Content -LiteralPath "$sdkRoot/Include/vulkan/$_" -TotalCount 9 } |
        Select-String -Pattern 'Copyright.+' | ForEach-Object { $_.Matches[0].Value } | Select-Object -Unique
    if (!$owners) { throw "Missing copyright for $name" }
    $body = @($owners; 'Licensed under the Apache License, Version 2.0, included at the end of this file.') -join "`n"
    Get-Notice $name ('Vulkan SDK ' + (Split-Path $sdkRoot -Leaf)) "KhronosGroup/$name" $purpose $body
}

foreach ($preset in 'x64-release', 'x86-release') {
    & "$PSScriptRoot/build.ps1" -Preset $preset -Target lsfg
    if ($LASTEXITCODE) { throw "Build failed for $preset" }
}
$cache = Get-Content -Raw -LiteralPath "$root/build/x64-release/CMakeCache.txt"
if ($cache -notmatch '(?m)^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)\s*$') {
    throw 'Missing CMake project version'
}
$version = $Matches[1]
$x64 = "$root/build/x64-release/lsfg.addon64"
$x86 = "$root/build/x86-release/lsfg.addon32"
Assert-Addon $x64 0x8664 "$version.0"
Assert-Addon $x86 0x014c "$version.0"

$notices = @(
    Get-DependencyNotice minhook 'MinHook' 'Intercept graphics API calls.'
    Get-DependencyNotice imgui 'Dear ImGui' 'Draw the settings panel.'
    Get-DependencyNotice reshade_sdk 'ReShade headers' 'Register the add-on and access runtime services.' 'LICENSE.md'
    Get-VulkanNotice 'Vulkan-Headers' 'Declare Vulkan API types and functions.' 'vulkan.h'
    Get-VulkanNotice 'Vulkan-Utility-Libraries' 'Provide Vulkan structure helpers and containers.' @(
        'utility/vk_small_containers.hpp', 'utility/vk_struct_helper.hpp')
    [IO.File]::ReadAllText("$root/cmake/licenses/Apache-2.0.txt").Trim("`r", "`n")
)
$dist = Join-Path $root 'dist'
$null = New-Item -ItemType Directory -Path $dist -Force
$noticePath = Join-Path $dist 'THIRD_PARTY_NOTICES.txt'
$text = ($notices -join ("`n`n" + '-' * 78 + "`n`n")) -replace "`r?`n", "`r`n"
[IO.File]::WriteAllText($noticePath, $text + "`r`n", [Text.UTF8Encoding]::new($false))
$files = @($x64, $x86, $noticePath)
foreach ($name in 'README.md', 'README.zh-CN.md', 'LICENSE') {
    $path = Join-Path $root $name
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        $files += $path
    } elseif ($name -ne 'LICENSE') {
        Write-Warning "Missing $name, skipping"
    }
}
foreach ($path in $files) {
    if ((Split-Path $path -Leaf) -like 'Lossless*.dll') { throw 'Cannot distribute Lossless DLLs' }
}
$zip = Join-Path $dist "lsfg-reshade-$version.zip"
Compress-Archive -LiteralPath $files -DestinationPath $zip -Force
# Keep the relative benchmark links in both READMEs usable offline. The raw
# measurements are a separate download. Never package a sandbox directory.
$report = Join-Path $root 'docs/benchmarks'
$archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Update)
try {
    foreach ($item in Get-ChildItem -LiteralPath $report -File | Sort-Object Name) {
        if ($item.Name -notmatch '^(README(\.zh-CN)?\.md|lsfg-latency-(en|zh-CN)\.png|[a-z0-9-]+-(rounds|pairs)\.csv|[a-z0-9-]+-run\.json)$') { continue }
        $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $item.FullName, "docs/benchmarks/$($item.Name)")
    }
} finally {
    $archive.Dispose()
}
Write-Output $zip
Write-Output "SHA-256 $((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash)"
