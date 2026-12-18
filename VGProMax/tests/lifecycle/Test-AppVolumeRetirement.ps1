param(
    [Parameter(Mandatory)] [string] $QtRoot,
    [string] $TiffRoot
)

# Run from an x64 Visual Studio Developer PowerShell. No project outputs are used.
$ErrorActionPreference = 'Stop'
if (!$TiffRoot) {
    $repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
    $deps = if ($env:VGProMax_DEPS) { $env:VGProMax_DEPS } else { Join-Path $repoRoot 'external' }
    $TiffRoot = Join-Path $deps 'install/libtiff/x64/Release'
}
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$tiff = (Resolve-Path -LiteralPath $TiffRoot).Path
$app = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $app '..')).Path
$tmpRoot = Join-Path $repoRoot 'tmp'
$null = New-Item -ItemType Directory -Force -Path $tmpRoot
$out = New-Item -ItemType Directory -Path (Join-Path $tmpRoot ('vgpro-app-retirement-' + [guid]::NewGuid().ToString('N')))
Write-Host "App retirement test output: $($out.FullName)"

$previousPath = $env:PATH
Push-Location -LiteralPath $out.FullName
try {
    $options = @(
        '/nologo', '/EHsc', '/std:c++20', '/Zc:__cplusplus', '/permissive-', '/utf-8', '/MT', '/O2', '/W4', '/WX',
        '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/external:anglebrackets', '/external:W0',
        "/I$qt/include", "/I$qt/include/QtCore", "/I$tiff/include",
        (Join-Path $PSScriptRoot 'AppVolumeRetirementTests.cpp'),
        (Join-Path $app 'app/AppVolumeLoadJob.cpp'), (Join-Path $app 'imaging/RawData.cpp'),
        '/Fe:AppVolumeRetirementTests.exe', '/link', "/LIBPATH:$qt/lib", 'Qt6Core.lib', (Join-Path $tiff 'lib/tiff.lib')
    )
    & $cl @options
    if ($LASTEXITCODE -ne 0) { throw 'AppVolumeRetirementTests build failed.' }

    $env:PATH = "$qt/bin;$previousPath"
    $stdout = Join-Path $out.FullName 'stdout.log'
    $stderr = Join-Path $out.FullName 'stderr.log'
    $test = Start-Process -FilePath (Join-Path $out.FullName 'AppVolumeRetirementTests.exe') -WorkingDirectory $out.FullName `
        -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    try {
        if (!$test.WaitForExit(20000)) {
            $test.Kill()
            $test.WaitForExit()
            throw 'AppVolumeRetirementTests timed out (possible cancel/join deadlock).'
        }
        Get-Content -LiteralPath $stdout, $stderr
        if ($test.ExitCode -ne 0) { throw "AppVolumeRetirementTests failed: $($test.ExitCode)" }
    } finally {
        $test.Dispose()
    }
} finally {
    Pop-Location
    $env:PATH = $previousPath
}
