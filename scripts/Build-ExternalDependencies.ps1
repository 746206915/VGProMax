[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [string]$CacheRoot = $env:VGProMax_DEPS,
    [string]$VisualStudioPath = $env:VSINSTALLDIR
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (-not $CacheRoot) { $CacheRoot = Join-Path $repoRoot 'external' }
$cacheRoot = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CacheRoot))
$repoPrefix = $repoRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
$repoExternalRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'external')).TrimEnd([IO.Path]::DirectorySeparatorChar)
$repoExternalPrefix = $repoExternalRoot + [IO.Path]::DirectorySeparatorChar

function Assert-CachePath([string]$Path) {
    $insideRepository = $Path.Equals($repoRoot, [StringComparison]::OrdinalIgnoreCase) -or
        $Path.StartsWith($repoPrefix, [StringComparison]::OrdinalIgnoreCase)
    $insideIgnoredCache = $Path.Equals($repoExternalRoot, [StringComparison]::OrdinalIgnoreCase) -or
        $Path.StartsWith($repoExternalPrefix, [StringComparison]::OrdinalIgnoreCase)
    if ($insideRepository -and -not $insideIgnoredCache) {
        throw "Dependency cache paths must be outside the repository or under its ignored external directory: $Path"
    }
    for ($part = $Path; $part; $part = [IO.Path]::GetDirectoryName($part)) {
        if ((Test-Path -LiteralPath $part) -and
            ((Get-Item -LiteralPath $part -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Dependency cache paths must not traverse symlinks or junctions: $part"
        }
    }
}

function Ensure-Source([string]$Destination, [string]$Url, [string]$Tag, [string]$Commit) {
    $tagRef = "refs/tags/$Tag"
    $gitDir = Join-Path $Destination '.git'
    Assert-CachePath $gitDir
    if (-not (Test-Path -LiteralPath $gitDir -PathType Container)) {
        if (Test-Path -LiteralPath $Destination) { throw "Expected a standalone Git clone at $Destination" }
        & git clone --depth 1 --branch $Tag $Url $Destination
        if ($LASTEXITCODE -ne 0) { throw "git clone failed for $Url (exit $LASTEXITCODE)" }
    } else {
        $origin = & git -C $Destination remote get-url origin
        if ($LASTEXITCODE -ne 0 -or $origin -cne $Url) { throw "Unexpected origin for ${Destination}: $origin" }
        & git -C $Destination show-ref --verify --quiet $tagRef
        if ($LASTEXITCODE -eq 1) {
            & git -C $Destination fetch --depth 1 --no-tags origin "${tagRef}:${tagRef}"
            if ($LASTEXITCODE -ne 0) { throw "git fetch failed for $Url (exit $LASTEXITCODE)" }
        } elseif ($LASTEXITCODE -ne 0) {
            throw "Could not check cached tag $Tag in $Destination"
        } else {
            Write-Host "Using cached tag $Tag in $Destination"
        }
    }
    $resolvedCommit = & git -C $Destination rev-parse --verify "${tagRef}^{commit}"
    if ($LASTEXITCODE -ne 0 -or $resolvedCommit -ne $Commit) {
        throw "Pinned tag $Tag for $Url resolved to $resolvedCommit, expected $Commit"
    }
    $changes = & git -C $Destination status --porcelain --untracked-files=all
    if ($LASTEXITCODE -ne 0 -or $changes) { throw "Expected a clean source cache at $Destination" }
    $head = & git -C $Destination rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0) { throw "Could not read HEAD in $Destination" }
    if ($head -ne $Commit) {
        & git -C $Destination checkout --detach $Commit
        if ($LASTEXITCODE -ne 0) { throw "git checkout failed for $Url (exit $LASTEXITCODE)" }
    }
}

$sourcesDir = Join-Path $cacheRoot 'sources'
$tiffSource = Join-Path $sourcesDir 'libtiff'
$jsonSource = Join-Path $sourcesDir 'nlohmann-json'
$buildDir = Join-Path $cacheRoot "build/libtiff/x64/$Configuration"
$installDir = Join-Path $cacheRoot "install/libtiff/x64/$Configuration"
$cacheFile = Join-Path $buildDir 'CMakeCache.txt'
$library = Join-Path $installDir 'lib/tiff.lib'
$nativeLibrary = if ($Configuration -eq 'Debug') { Join-Path $installDir 'lib/tiffd.lib' } else { $library }
$header = Join-Path $installDir 'include/tiffio.h'
$jsonHeader = Join-Path $jsonSource 'single_include/nlohmann/json.hpp'
foreach ($path in @($cacheRoot, $tiffSource, $jsonHeader, $cacheFile, $nativeLibrary, $library, $header)) {
    Assert-CachePath $path
}

$vsPath = $null
if ($VisualStudioPath -and (Test-Path -LiteralPath $VisualStudioPath -PathType Container)) {
    $vsPath = (Resolve-Path -LiteralPath $VisualStudioPath).ProviderPath
} else {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) { throw "Visual Studio locator was not found: $vswhere" }
    $vsPath = & $vswhere -latest -products '*' -version '[18.0,19.0)' -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $vsPath) { throw 'Install Visual Studio 2026 with MSBuild and the v145 x64 C++ toolset.' }
}
$vcTools = Join-Path $vsPath 'VC/Tools/MSVC'
if (-not (Test-Path -LiteralPath $vcTools -PathType Container)) {
    throw "The selected Visual Studio installation has no MSVC C++ toolset: '$vsPath'."
}
$generator = 'Visual Studio 18 2026'
$toolset = 'v145'
$cmake = Join-Path $vsPath 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
if (-not (Test-Path -LiteralPath $cmake -PathType Leaf)) {
    $cmakeCommand = Get-Command cmake -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $cmakeCommand) { throw "CMake was not found in Visual Studio or PATH for generator $generator." }
    $cmake = $cmakeCommand.Source
}
$cmakeHelp = & $cmake --help
if ($LASTEXITCODE -ne 0 -or -not ($cmakeHelp -match [regex]::Escape($generator))) {
    throw "CMake at $cmake does not support the $generator generator. Use CMake 4.2 or newer."
}

$null = New-Item -ItemType Directory -Path $sourcesDir -Force
Ensure-Source $tiffSource 'https://gitlab.com/libtiff/libtiff.git' 'v4.7.2' 'd01a94be176f5f6a87f7ee1c0b32e65416aa2b4d'
Ensure-Source $jsonSource 'https://github.com/nlohmann/json.git' 'v3.12.0' '55f93686c01528224f448c19128836e7df245f72'

$vsInstance = $vsPath.Replace('\', '/')
$configureArgs = @(
    '-S', $tiffSource, '-B', $buildDir, '-G', $generator, '-A', 'x64', '-T', $toolset
    "-DCMAKE_GENERATOR_INSTANCE=$vsInstance", '-DCMAKE_TOOLCHAIN_FILE:FILEPATH='
    "-DCMAKE_INSTALL_PREFIX:PATH=$installDir", '-DCMAKE_INSTALL_LIBDIR:PATH=lib', '-DCMAKE_INSTALL_INCLUDEDIR:PATH=include'
    '-DBUILD_SHARED_LIBS=OFF', '-Dtiff-static=ON', '-Dtiff-install=ON', '-Dwin32-io=ON'
    '-DCMAKE_POLICY_DEFAULT_CMP0091:STRING=NEW', '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded'
    '-Dtiff-tools=OFF', '-Dtiff-tests=OFF', '-Dtiff-contrib=OFF', '-Dtiff-docs=OFF'
    '-Dzlib=OFF', '-Dlibdeflate=OFF', '-Djpeg=OFF', '-Djbig=OFF', '-Dlerc=OFF', '-Dlzma=OFF', '-Dzstd=OFF', '-Dwebp=OFF'
)
if (Test-Path -LiteralPath $cacheFile -PathType Leaf) {
    $cache = (Get-Content -LiteralPath $cacheFile) -replace '^([A-Z0-9_]+):[^=]+=', '$1='
    $required = @(
        "CMAKE_HOME_DIRECTORY=$($tiffSource.Replace('\', '/'))"
        "CMAKE_GENERATOR=$generator"
        "CMAKE_GENERATOR_INSTANCE=$vsInstance"
        'CMAKE_GENERATOR_PLATFORM=x64'
        "CMAKE_GENERATOR_TOOLSET=$toolset"
        'CMAKE_POLICY_DEFAULT_CMP0091=NEW'
    )
    if (($required | Where-Object { $_ -notin $cache }) -or ($cache -match '^CMAKE_TOOLCHAIN_FILE=.+$')) {
        Write-Host "Refreshing incompatible CMake cache at $buildDir"
        $configureArgs += '--fresh'
    }
}
Write-Host "Building libtiff x64/$Configuration with $generator ($toolset) using $cmake"
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed (exit $LASTEXITCODE)" }
& $cmake --build $buildDir --config $Configuration --target INSTALL --parallel
if ($LASTEXITCODE -ne 0) { throw "LibTIFF build/install failed (exit $LASTEXITCODE)" }

if ($nativeLibrary -ne $library) {
    Copy-Item -LiteralPath $nativeLibrary -Destination $library -Force
}
foreach ($artifact in @($library, $header, $jsonHeader)) {
    if (-not (Test-Path -LiteralPath $artifact -PathType Leaf)) { throw "Missing dependency artifact: $artifact" }
    Write-Host "Verified $artifact"
}
