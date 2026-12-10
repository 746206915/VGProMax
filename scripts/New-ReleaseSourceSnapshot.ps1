[CmdletBinding(DefaultParameterSetName = 'Snapshot')]
param(
    [Parameter(Mandatory = $true, ParameterSetName = 'Snapshot')][string]$OutputDirectory,
    [Parameter(Mandatory = $true, ParameterSetName = 'Inventory')][switch]$InventoryOnly
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$entryFiles = 'VGProMax.slnx', 'VGProMax.props', 'Tiff.props', 'QtVarsCache.targets', 'README.md'

function Get-SourceInventory {
    $paths = @(& git -C $repo -c core.quotePath=false ls-files --cached --others --exclude-standard -- `
        AutoSliceLocator Calib FDKRecon IterativeRecon VGProMax VolumeSlice scripts tools/diagnostics $entryFiles `
        ':(exclude,glob,icase)**/tests/**' ':(exclude,glob)**/third_party/**' ':(exclude,glob)**/x64/**')
    if ($LASTEXITCODE -ne 0) { throw 'Could not enumerate the release source tree.' }
    foreach ($path in ($paths | Sort-Object -Unique)) {
        if ($path -match '(?:^|/)\.\.(?:/|$)|["\\:]|\.(dll|exe|lib|obj|pdb|exp|zip|binlog)$') {
            throw "Unexpected release source entry: '$path'."
        }
        $file = Join-Path $repo $path
        if (Test-Path -LiteralPath $file -PathType Leaf) {
            [pscustomobject]@{ Path = $path; SHA256 = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash }
        }
    }
}

$manifest = @(Get-SourceInventory)
$sourcePaths = @($manifest.Path)
foreach ($required in $entryFiles + @('VGProMax/VGProMax.vcxproj', 'IterativeRecon/IterativeRecon.vcxproj',
    'IterativeRecon/core/IterativeRecon.cpp', 'IterativeRecon/core/IterativeCudaABI.h',
    'IterativeRecon/cuda/IterativeCuda.cu', 'IterativeRecon/include/IterativeReconApi.h',
    'VGProMax/app/main.cpp', 'VGProMax/app/StartupLog.h',
    'tools/diagnostics/Diagnose-VGProMax.cmd', 'tools/diagnostics/Diagnose-VGProMax.ps1')) {
    if ($required -notin $sourcePaths) { throw "Missing release source: '$required'." }
}

$appItems = @{}
foreach ($relative in $sourcePaths -like '*.vcxproj') {
    $projectFile = Join-Path $repo $relative
    $projectDir = Split-Path -Parent $projectFile
    $project = [xml][IO.File]::ReadAllText($projectFile)
    $items = @{}
    foreach ($item in $project.SelectNodes('//*[@Include]') | Where-Object LocalName -in 'ClCompile', 'ClInclude', 'CudaCompile', 'QtMoc', 'None', 'ProjectReference') {
        $fullPath = [IO.Path]::GetFullPath((Join-Path $projectDir $item.Include))
        if (-not $fullPath.StartsWith("$repo\", [StringComparison]::OrdinalIgnoreCase)) {
            throw "Project item is outside the repository: '$relative' -> '$($item.Include)'."
        }
        $path = $fullPath.Substring($repo.Length + 1).Replace('\', '/')
        if ($items.ContainsKey($path)) {
            throw "Project item is listed twice: '$relative' -> '$path'."
        }
        if ($path -notin $sourcePaths) {
            $isIgnoredNoneItem = $false
            if ($item.LocalName -eq 'None') {
                & git -C $repo check-ignore --quiet -- $path
                $isIgnoredNoneItem = $LASTEXITCODE -eq 0
            }
            if (-not $isIgnoredNoneItem) {
                throw "Project item is missing from the source manifest: '$relative' -> '$path'."
            }
            continue
        }
        $items[$path] = $item.LocalName
    }
    if ($relative -eq 'VGProMax/VGProMax.vcxproj') { $appItems = $items }
}
foreach ($path in $sourcePaths -like 'VGProMax/ui/*') {
    $validKinds = switch ([IO.Path]::GetExtension($path)) {
        '.cpp' { 'ClCompile' }
        { $_ -in '.h', '.hpp' } { 'ClInclude', 'QtMoc' }
        { $_ -in '.vert', '.frag', '.glsl', '.comp', '.geom', '.tesc', '.tese' } { 'None' }
    }
    if ($validKinds -and $appItems[$path] -notin $validKinds) {
        throw "Render input is missing or misclassified in VGProMax.vcxproj: '$path'."
    }
}

if ($InventoryOnly) { $manifest; return }

$releaseRoot = (Resolve-Path -LiteralPath (Join-Path $env:LOCALAPPDATA 'VGProMax\releases')).ProviderPath
$output = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).TrimEnd('\')
if (-not $output.StartsWith("$releaseRoot\", [StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $output)) {
    throw "Use a new snapshot directory under '$releaseRoot': '$output'."
}
$parent = Get-Item -LiteralPath (Split-Path -Parent $output)
while ($parent) {
    if ($parent -isnot [IO.DirectoryInfo] -or ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Snapshot parent is not an ordinary directory: '$parent'."
    }
    $parent = $parent.Parent
}
$sourceDir = Join-Path $output 'src'
$csv = Join-Path $output 'source-sha256.csv'
foreach ($entry in $manifest) {
    $destination = Join-Path $sourceDir $entry.Path
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
    [IO.File]::Copy((Join-Path $repo $entry.Path), $destination)
    if ((Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash -cne $entry.SHA256) {
        throw "Source changed when taking snapshot: '$($entry.Path)'."
    }
}
if (Compare-Object $manifest @(Get-SourceInventory) -Property Path, SHA256) {
    throw 'Source inventory changed during snapshot. Use a new output directory after freeze.'
}
$manifest | Export-Csv -LiteralPath $csv -NoTypeInformation -Encoding UTF8
[pscustomobject]@{ SourceDirectory = $sourceDir; Manifest = $csv; SHA256 = (Get-FileHash -LiteralPath $csv).Hash; Files = $manifest.Count }
