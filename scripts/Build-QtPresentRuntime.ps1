[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$OutputDirectory,
    [string]$QtBaseRepository,
    [ValidateRange(1, 128)][int]$Parallel = 4
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'QtPresentRuntime.ps1')
$patch = Get-QtPresentPatch
if (-not $QtBaseRepository) { $QtBaseRepository = $patch.Source }
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64' -or $env:VisualStudioVersion -ne '18.0') {
    throw 'Run this script in a Visual Studio 2026 x64 developer shell.'
}
foreach ($tool in 'cl.exe', 'git.exe') {
    $null = Get-Command $tool -CommandType Application
}
$bundledTools = Join-Path $env:VSINSTALLDIR 'Common7/IDE/CommonExtensions/Microsoft/CMake'
$cmake = Join-Path $bundledTools 'CMake/bin/cmake.exe'
$ninja = Join-Path $bundledTools 'Ninja/ninja.exe'
if (-not (Test-Path -LiteralPath $cmake -PathType Leaf)) {
    $cmake = (Get-Command cmake.exe -CommandType Application).Source
}
if (-not (Test-Path -LiteralPath $ninja -PathType Leaf)) {
    $ninja = (Get-Command ninja.exe -CommandType Application).Source
}

$output = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).TrimEnd('\')
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).ProviderPath.TrimEnd('\')
$validationRoot = [IO.Path]::GetFullPath((Join-Path $repo 'validation')).TrimEnd('\')
if (-not $output.StartsWith("$validationRoot\", [StringComparison]::OrdinalIgnoreCase) -or
    (Test-Path -LiteralPath $output)) {
    throw "Use a new output directory under the repository's ignored validation directory: '$output'."
}

$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $output)
$null = New-Item -ItemType Directory -Path $output
$source = Join-Path $output 'qtbase'
$build = Join-Path $output 'build'
& git -c core.autocrlf=false clone --depth 1 --branch "v$($patch.Version)" -- $QtBaseRepository $source
if ($LASTEXITCODE -ne 0) { throw 'QtBase source checkout failed.' }
$head = & git -C $source rev-parse --verify HEAD
if ($LASTEXITCODE -ne 0 -or $head -cne $patch.Commit) { throw "Unexpected QtBase source commit: '$head'." }
$changes = & git -C $source status --porcelain --untracked-files=all
if ($LASTEXITCODE -ne 0 -or $changes) { throw "Expected a clean QtBase source tree: '$source'." }
& git -C $source -c core.autocrlf=false apply --check --index --ignore-space-change --ignore-whitespace $patch.Path
if ($LASTEXITCODE -ne 0) { throw 'The Vulkan presentation patch failed its applicability check.' }
& git -C $source -c core.autocrlf=false apply --index --ignore-space-change --ignore-whitespace $patch.Path
if ($LASTEXITCODE -ne 0) { throw 'Could not apply the Vulkan presentation patch.' }

$configureArgs = @(
    '-S', $source, '-B', $build, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM:FILEPATH=$ninja",
    '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_INSTALL_PREFIX:PATH=$(Join-Path $output 'install')",
    '-DQT_BUILD_TESTS=OFF', '-DQT_BUILD_EXAMPLES=OFF', '-DFEATURE_vulkan=ON',
    '-DFEATURE_openssl=OFF', '-DFEATURE_sql=OFF', '-DFEATURE_dbus=OFF',
    '-DFEATURE_printsupport=OFF', '-DFEATURE_concurrent=OFF', '-DFEATURE_xml=OFF',
    '-DFEATURE_testlib=OFF', '-DFEATURE_icu=OFF'
)
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "QtBase configure failed (exit $LASTEXITCODE)." }
& $cmake --build $build --target Gui QWindowsIntegrationPlugin --parallel $Parallel
if ($LASTEXITCODE -ne 0) { throw "QtBase build failed (exit $LASTEXITCODE)." }

$runtime = Join-Path $output 'runtime'
$null = New-Item -ItemType Directory -Path (Join-Path $runtime 'platforms')
$files = foreach ($relative in 'Qt6Gui.dll', 'platforms\qwindows.dll') {
    $prefix = if ($relative -eq 'Qt6Gui.dll') { 'bin' } else { 'plugins' }
    $binary = Join-Path (Join-Path $build $prefix) $relative
    $destination = Join-Path $runtime $relative
    [IO.File]::Copy($binary, $destination)
    @{ Path = $relative; SHA256 = Get-QtPresentSha256 $destination }
}
$manifest = @{
    QtVersion = $patch.Version
    QtBaseSource = $patch.Source
    QtBaseCommit = $patch.Commit
    PatchSHA256 = Get-QtPresentSha256 $patch.Path
    Files = @($files)
} | ConvertTo-Json -Depth 4
Set-Content -LiteralPath (Join-Path $runtime 'qt-present-runtime.json') -Value $manifest -Encoding ASCII
$null = Get-QtPresentRuntime $runtime $patch.Version
Write-Output $runtime
