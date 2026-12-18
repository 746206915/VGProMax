param(
    [Parameter(Mandatory = $true)]
    [string] $DllPath,
    [string] $VisualStudioRoot = 'C:\Program Files\Microsoft Visual Studio\18\Community',
    [string] $OutputRoot
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$dll = (Resolve-Path -LiteralPath $DllPath).Path
if (-not $OutputRoot) { $OutputRoot = Join-Path $env:TEMP 'vgpromax-calib-api-tests' }
$output = [IO.Path]::GetFullPath($OutputRoot)
New-Item -ItemType Directory -Force -Path $output | Out-Null
$build = Join-Path $output ('api-' + [guid]::NewGuid().ToString('N'))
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
$include = Join-Path $root 'Calib\include'
$exe = Join-Path $build 'CalibApiTests.exe'
$compileLog = Join-Path $build 'compile.log'
$headerSource = Join-Path $build 'PublicHeaderC.c'
@'
#include "CalibApi.h"
int header_is_c_compatible(void) {
    CalibTargetPoint target = {0};
    CalibMultiResult result = {0};
    return (int)target.xMm + (int)result.sampleCount + CALIB_MAX_TARGETS;
}
'@ | Set-Content -LiteralPath $headerSource -Encoding ascii
Push-Location -LiteralPath $build
try {
    & $compiler '/nologo' '/utf-8' '/W4' '/WX' '/TC' '/c' "/I$include" $headerSource *> $compileLog
    $testCompileExit = $LASTEXITCODE
    if ($testCompileExit -eq 0) {
        & $compiler '/nologo' '/EHsc' '/std:c++20' '/permissive-' '/utf-8' '/W4' '/WX' '/O2' '/MT' `
            '/DNOMINMAX' "/I$include" (Join-Path $PSScriptRoot 'CalibApiTests.cpp') `
            "/Fe$exe" '/link' '/MACHINE:X64' 'kernel32.lib' *>> $compileLog
        $testCompileExit = $LASTEXITCODE
    }
    Set-Content -LiteralPath (Join-Path $build 'compile.exit.txt') -Value $testCompileExit -Encoding ascii
    if ($testCompileExit -ne 0) {
        Get-Content -LiteralPath $compileLog
        throw "Calib API test compilation failed (exit $testCompileExit)."
    }
    $dllHash = Get-FileHash -LiteralPath $dll -Algorithm SHA256
    @("DllPath=$dll", "SHA256=$($dllHash.Hash)", "Length=$((Get-Item -LiteralPath $dll).Length)") |
        Set-Content -LiteralPath (Join-Path $build 'dll-evidence.txt') -Encoding utf8
    $stdoutPath = Join-Path $build 'tests.stdout.log'
    $stderrPath = Join-Path $build 'tests.stderr.log'
    $stdout = @(& $exe $dll 2> $stderrPath)
    $testExit = $LASTEXITCODE
    $stdout | Set-Content -LiteralPath $stdoutPath -Encoding utf8
    Set-Content -LiteralPath (Join-Path $build 'tests.exit.txt') -Value $testExit -Encoding ascii
    $stdout | ForEach-Object { Write-Output $_ }
    Write-Output "TEST_OUTPUT=$build"
    if ($testExit -ne 0) { throw "Calib API tests failed (exit $testExit)." }
} finally {
    Pop-Location
}
