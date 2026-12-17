param(
    [string] $VisualStudioRoot = 'C:\Program Files\Microsoft Visual Studio\18\Community',
    [string] $QtRoot = 'C:\Qt\6.12.1\msvc2022_64',
    [string] $ReferenceJson,
    [string] $OutputRoot
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
if (-not $OutputRoot) { $OutputRoot = Join-Path $root 'test-results\calibration-target-config' }
$output = [IO.Path]::GetFullPath($OutputRoot)
New-Item -ItemType Directory -Force -Path $output | Out-Null
$build = Join-Path $output ('json-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $build | Out-Null
$compilerEnvironment = Join-Path $VisualStudioRoot 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $compilerEnvironment -PathType Leaf)) {
    throw "Visual Studio x64 compiler setup is missing at $compilerEnvironment"
}
$environmentLines = & $env:ComSpec /d /s /c ('call "{0}" >nul && set' -f $compilerEnvironment)
if ($LASTEXITCODE -ne 0) { throw "Could not initialize Visual Studio x64 compiler (exit $LASTEXITCODE)." }
foreach ($line in $environmentLines) {
    if ($line -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "Env:$($matches[1])" -Value $matches[2] }
}
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source
$exe = Join-Path $build 'CalibrationTargetConfigTests.exe'
$source = Join-Path $PSScriptRoot 'CalibrationTargetConfigTests.cpp'
$compileLog = Join-Path $build 'compile.log'
Push-Location -LiteralPath $build
try {
    & $compiler '/nologo' '/EHsc' '/std:c++20' '/Zc:__cplusplus' '/permissive-' '/utf-8' '/W4' '/WX' `
        '/O2' '/MT' '/DNDEBUG' '/DNOMINMAX' '/DQT_NO_KEYWORDS' '/DQT_CORE_LIB' `
        '/external:anglebrackets' '/external:W0' "/I$qt\include" "/I$qt\include\QtCore" `
        $source "/Fe$exe" '/link' '/MACHINE:X64' "/LIBPATH:$qt\lib" 'Qt6Core.lib' *> $compileLog
    $compileExitCode = $LASTEXITCODE
    Set-Content -LiteralPath (Join-Path $build 'compile.exit.txt') -Value $compileExitCode -Encoding ascii
    if ($compileExitCode -ne 0) {
        Get-Content -LiteralPath $compileLog
        throw "Calibration target JSON test compilation failed (exit $compileExitCode)."
    }

    $originalPath = $env:PATH
    $env:PATH = "$qt\bin;$env:PATH"
    $arguments = @()
    if ($ReferenceJson) { $arguments = @((Resolve-Path -LiteralPath $ReferenceJson).Path) }
    $stdout = @(& $exe @arguments 2> (Join-Path $build 'tests.stderr.log'))
    $testExitCode = $LASTEXITCODE
    $stdout | Set-Content -LiteralPath (Join-Path $build 'tests.stdout.log') -Encoding utf8
    Set-Content -LiteralPath (Join-Path $build 'tests.exit.txt') -Value $testExitCode -Encoding ascii
    $stdout | ForEach-Object { Write-Output $_ }
    Write-Output "TEST_OUTPUT=$build"
    if ($testExitCode -ne 0) { throw "Calibration target JSON tests failed (exit $testExitCode)." }
} finally {
    if ($originalPath) { $env:PATH = $originalPath }
    Pop-Location
}
