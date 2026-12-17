param(
    [string]$VisualStudioRoot = 'C:\Program Files\Microsoft Visual Studio\18\Community',
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $repoRoot 'test-results\ball-uint16-edge-tests' }
$testSource = Join-Path $PSScriptRoot 'BallUInt16EdgeTests.cpp'
$circleFitSource = Join-Path $PSScriptRoot '..\src\BallCircleFit.cpp'
$uint16DetectorSource = Join-Path $PSScriptRoot '..\src\BallUInt16EdgeDetector.cpp'
$openCvRoot = 'C:\opencv'
$openCvIncludeDirectory = Join-Path $openCvRoot 'include'
$openCvLibraryDirectory = Join-Path $openCvRoot 'lib'
$openCvLibrary = Join-Path $openCvLibraryDirectory 'opencv_world4120.lib'
$compilerEnvironment = Join-Path $VisualStudioRoot 'VC\Auxiliary\Build\vcvars64.bat'

if (-not (Test-Path -LiteralPath $compilerEnvironment)) {
    throw "Visual Studio x64 compiler setup is missing at $compilerEnvironment"
}
foreach ($path in @($testSource, $circleFitSource, $uint16DetectorSource,
                    $openCvIncludeDirectory, $openCvLibrary)) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Direct UInt16 detector dependency is missing at $path" }
}

$resolvedOutput = [System.IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Force -Path $resolvedOutput | Out-Null
$resolvedOutput = (Resolve-Path -LiteralPath $resolvedOutput).Path

$environmentLines = & $env:ComSpec /d /s /c ('call "{0}" >nul && set' -f $compilerEnvironment)
if ($LASTEXITCODE -ne 0) {
    throw "Could not initialize the Visual Studio x64 compiler (exit $LASTEXITCODE)"
}
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -LiteralPath "Env:$($matches[1])" -Value $matches[2]
    }
}

$compiler = Get-Command 'cl.exe' -ErrorAction SilentlyContinue
if (-not $compiler) {
    throw 'Visual Studio x64 compiler is not available after initialization.'
}

$outputExe = Join-Path $resolvedOutput 'BallUInt16EdgeTests.exe'
$testArguments = @(
    '/nologo',
    '/EHsc',
    '/std:c++20',
    '/Zc:__cplusplus',
    '/permissive-',
    '/utf-8',
    '/W4',
    '/WX',
    '/O2',
    '/MT',
    '/DNOMINMAX',
    "/external:I$openCvIncludeDirectory",
    '/external:W0',
    "/I$repoRoot\BallDetection\src",
    $testSource,
    $circleFitSource,
    $uint16DetectorSource,
    "/Fe$outputExe",
    "/link",
    "/LIBPATH:$openCvLibraryDirectory",
    'opencv_world4120.lib'
)

$env:PATH = $openCvRoot + '\bin;' + $env:PATH
Push-Location -LiteralPath $resolvedOutput
try {
    & $compiler.Source @testArguments
    if ($LASTEXITCODE -ne 0) {
        throw "Ball UInt16 edge test compilation failed with exit $LASTEXITCODE"
    }

    $stdoutPath = Join-Path $resolvedOutput 'tests.stdout.log'
    $stderrPath = Join-Path $resolvedOutput 'tests.stderr.log'
    $exitPath = Join-Path $resolvedOutput 'tests.exit.txt'
    $stdout = @(& $outputExe 2> $stderrPath)
    $testExitCode = $LASTEXITCODE
    $stdout | Set-Content -LiteralPath $stdoutPath -Encoding utf8
    Set-Content -LiteralPath $exitPath -Value $testExitCode -Encoding ascii
    $stdout | ForEach-Object { Write-Output $_ }
    if ($testExitCode -ne 0) {
        throw "Ball UInt16 edge tests failed with exit $testExitCode"
    }
} finally {
    Pop-Location
}
