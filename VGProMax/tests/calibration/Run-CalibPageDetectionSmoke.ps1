param(
    [string] $VisualStudioRoot = 'C:\Program Files\Microsoft Visual Studio\18\Community',
    [string] $QtRoot = 'C:\Qt\6.12.1\msvc2022_64',
    [Parameter(Mandatory = $true)]
    [string] $BallDetectionDll,
    [Parameter(Mandatory = $true)]
    [string] $CalibDll,
    [string] $OutputRoot
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$dll = (Resolve-Path -LiteralPath $BallDetectionDll).Path
$calibDllPath = (Resolve-Path -LiteralPath $CalibDll).Path
$dllDirectory = Split-Path -Parent $dll
$calibDllDirectory = Split-Path -Parent $calibDllPath
$detectionImportLibrary = [IO.Path]::ChangeExtension($dll, '.lib')
if (-not (Test-Path -LiteralPath $detectionImportLibrary -PathType Leaf)) {
    throw "BallDetection import library must sit beside the DLL at $detectionImportLibrary."
}
$calibImportLibrary = [IO.Path]::ChangeExtension($calibDllPath, '.lib')
if (-not (Test-Path -LiteralPath $calibImportLibrary -PathType Leaf)) {
    throw "Calib import library must sit beside its DLL at $calibImportLibrary."
}
if (-not $OutputRoot) { $OutputRoot = Join-Path $root 'test-results\calib-page-detection-smoke' }
$output = [IO.Path]::GetFullPath($OutputRoot)
New-Item -ItemType Directory -Force -Path $output | Out-Null
$output = (Resolve-Path -LiteralPath $output).Path
$build = Join-Path $output ('smoke-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $build | Out-Null
$exe = Join-Path $build 'CalibPageDetectionSmokeTests.exe'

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

$application = Join-Path $root 'VGProMax'
$calibrationUi = Join-Path $application 'ui\calibration'
$reconstructionUi = Join-Path $application 'ui\reconstruction'
$dependencyRoot = Join-Path $root 'external\sources\nlohmann-json\single_include'
$qtFlags = @(
    '/nologo', '/EHsc', '/std:c++20', '/Zc:__cplusplus', '/permissive-', '/utf-8', '/W4', '/WX', '/MT', '/O2',
    '/DNDEBUG', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/DQT_NO_KEYWORDS',
    '/DQT_CORE_LIB', '/DQT_GUI_LIB', '/DQT_WIDGETS_LIB',
    '/external:anglebrackets', '/external:W0',
    "/I$qt\include", "/I$qt\include\QtCore", "/I$qt\include\QtGui", "/I$qt\include\QtWidgets",
    "/I$application"
)
$qtFlags += "/I$root\FDKRecon\include", "/I$application\app", "/I$dependencyRoot"
$mocHeader = Join-Path $calibrationUi 'CalibPage.h'
$mocSource = Join-Path $build 'moc_CalibPage.cpp'
& (Join-Path $qt 'bin\moc.exe') '-DQT_NO_KEYWORDS' $mocHeader '-o' $mocSource
if ($LASTEXITCODE -ne 0) { throw 'CalibPage moc failed.' }
$reconMocHeader = Join-Path $reconstructionUi 'ReconPanel.h'
$reconMocSource = Join-Path $build 'moc_ReconPanel.cpp'
& (Join-Path $qt 'bin\moc.exe') '-DQT_NO_KEYWORDS' $reconMocHeader '-o' $reconMocSource
if ($LASTEXITCODE -ne 0) { throw 'ReconPanel moc failed.' }

$sources = @(
    (Join-Path $PSScriptRoot 'CalibPageDetectionSmokeTests.cpp'),
    (Join-Path $calibrationUi 'CalibPage.cpp'),
    (Join-Path $reconstructionUi 'ReconPanel.cpp'),
    $mocSource,
    $reconMocSource
)
$objects = [Collections.Generic.List[string]]::new()
Push-Location -LiteralPath $build
try {
    foreach ($source in $sources) {
        $object = Join-Path $build (([IO.Path]::GetFileNameWithoutExtension($source)) + '_' +
            [guid]::NewGuid().ToString('N') + '.obj')
        & $compiler @qtFlags '/c' $source "/Fo$object"
        if ($LASTEXITCODE -ne 0) { throw "CalibPage smoke compilation failed for $source (exit $LASTEXITCODE)." }
        $objects.Add($object)
    }
    & $compiler '/nologo' @($objects) '/link' '/MACHINE:X64' "/OUT:$exe" `
        "/LIBPATH:$qt\lib" 'Qt6Widgets.lib' 'Qt6Gui.lib' 'Qt6Core.lib' $detectionImportLibrary $calibImportLibrary
    if ($LASTEXITCODE -ne 0) { throw "CalibPage smoke linking failed (exit $LASTEXITCODE)." }

    $env:PATH = "$dllDirectory;$calibDllDirectory;$qt\bin;$env:PATH"
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_PLUGIN_PATH = Join-Path $qt 'plugins'
    $env:VGPRO_SMOKE_OUTPUT = $build
    $stdoutPath = Join-Path $build 'smoke.stdout.log'
    $stderrPath = Join-Path $build 'smoke.stderr.log'
    $exitPath = Join-Path $build 'smoke.exit.txt'
    $stdout = @(& $exe 2> $stderrPath)
    $testExitCode = $LASTEXITCODE
    $stdout | Set-Content -LiteralPath $stdoutPath -Encoding utf8
    Set-Content -LiteralPath $exitPath -Value $testExitCode -Encoding ascii
    $stdout | ForEach-Object { Write-Output $_ }
    Write-Output "SMOKE_LOG=$stdoutPath"
    Write-Output "SMOKE_EXIT=$testExitCode"
    if ($testExitCode -ne 0) { throw "CalibPage detection smoke failed (exit $testExitCode)." }
} finally {
    Pop-Location
}
