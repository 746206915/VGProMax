<#
.SYNOPSIS
Checks that FDKRecon and VolumeSlice do not depend on each other directly.
.DESCRIPTION
Reads production MSBuild items and statically resolvable repository imports and
includes, without loading SDKs or building. It does not evaluate MSBuild or
preprocessor conditions, or follow generated or computed imports/includes.
Application project references to either or both DLLs are allowed.
Optional DLL paths verify the PE import tables of those specific artifacts;
they do not verify which source revision produced the artifacts.
.EXAMPLE
.\scripts\Test-ModuleBoundaries.ps1
.EXAMPLE
.\scripts\Test-ModuleBoundaries.ps1 -FdkDll .\x64\Release\FDKRecon.dll -VolumeSliceDll .\x64\Release\VolumeSlice.dll
#>
[CmdletBinding()]
param(
    [string]$RepoRoot,
    [string]$FdkDll,
    [string]$VolumeSliceDll
)

$ErrorActionPreference = 'Stop'
if (-not $RepoRoot) { $RepoRoot = Join-Path $PSScriptRoot '..' }
$root = (Resolve-Path -LiteralPath $RepoRoot).ProviderPath
$separator = [IO.Path]::DirectorySeparatorChar
$rootPrefix = $root.TrimEnd($separator) + $separator
$violations = [Collections.Generic.List[string]]::new()
$cppTrivia = [regex] @'
(?s)(?<discard>R"(?<delimiter>[^\s()\\]{0,16})\(.*?\)\k<delimiter>"|/\*.*?\*/|//[^\r\n]*)|"(?:\\.|[^"\\\r\n])*"|'(?:\\.|[^'\\\r\n])*'
'@

function Test-RepoPath([string]$Path) {
    return $Path -eq $root -or ($Path -and $Path.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase) -and
        $Path.Substring($rootPrefix.Length) -notmatch '(?:^|[\\/])(?:third_party|vcpkg|vcpkg_installed)(?:[\\/]|$)')
}

function Resolve-ProjectPath([string]$Value, [string]$ProjectDir, [string]$FileDir, [string]$BaseDir = $ProjectDir) {
    $path = $Value.Trim().Trim('"').Replace('$(ProjectDir)', "$ProjectDir$separator")
    $path = $path.Replace('$(MSBuildProjectDirectory)', $ProjectDir).Replace('$(MSBuildThisFileDirectory)', "$FileDir$separator")
    $path = $path.Replace('$(VGProMaxProjectRoot)', $rootPrefix).Replace('/', $separator)
    if (-not $path -or $path -match '\$\(|%\(|@\(|[?*]') { return }
    if (-not [IO.Path]::IsPathRooted($path)) { $path = Join-Path $BaseDir $path }
    [IO.Path]::GetFullPath($path)
}

function Get-ProjectFiles([string]$Project) {
    $projectDir = Split-Path -Parent $Project
    $pending = [Collections.Generic.Queue[string]]::new()
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $pending.Enqueue($Project)
    foreach ($file in 'Directory.Build.props', 'Directory.Build.targets') {
        for ($dir = $projectDir; $dir -eq $root -or (Test-RepoPath $dir); $dir = Split-Path -Parent $dir) {
            $path = Join-Path $dir $file
            if (Test-Path -LiteralPath $path -PathType Leaf) { $pending.Enqueue($path); break }
            if ($dir -eq $root) { break }
        }
    }
    while ($pending.Count) {
        $path = $pending.Dequeue()
        if (-not $seen.Add($path)) { continue }
        $xml = [xml][IO.File]::ReadAllText($path)
        [pscustomobject]@{ Path = $path; Xml = $xml }
        foreach ($import in $xml.SelectNodes("//*[local-name()='Import'][@Project]")) {
            $fileDir = Split-Path -Parent $path
            $importPath = Resolve-ProjectPath $import.GetAttribute('Project') $projectDir $fileDir $fileDir
            if ((Test-RepoPath $importPath) -and (Test-Path -LiteralPath $importPath -PathType Leaf)) {
                $pending.Enqueue($importPath)
            }
        }
    }
}

function Read-Source([string]$Path) {
    $text = [IO.File]::ReadAllText($Path) -replace '\\\r?\n', ''
    $cppTrivia.Replace($text, {
        param($match)
        if ($match.Groups['discard'].Success) { $match.Value -replace '[^\r\n]', ' ' }
        else { $match.Value }
    })
}

function Get-ApiPattern([string]$Header, [string]$Prefix) {
    $names = @([regex]::Matches((Read-Source $Header), "\b(${Prefix}_\w+)\s*\(") | ForEach-Object {
        [regex]::Escape($_.Groups[1].Value)
    })
    if (-not $names) { throw "No $Prefix API declarations in $Header" }
    '\b(?:' + ($names -join '|') + ')\b'
}

function Test-Module([string]$Name, [string]$Peer, [string]$PeerHeader, [string]$PeerApi) {
    $project = Join-Path $root "$Name/$Name.vcxproj"
    $projectDir = Split-Path -Parent $project
    $peerPrefix = (Join-Path $root $Peer) + $separator
    $peerBinary = '(?<![\w.-])' + [regex]::Escape($Peer) + '\.(?:lib|dll)(?![\w.-])'
    $includeDirs = [Collections.Generic.List[string]]::new()
    $pending = [Collections.Generic.Queue[string]]::new()
    $includes = [Collections.Generic.List[string]]::new()
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $unitCount = 0
    foreach ($file in Get-ProjectFiles $project) {
        $fileDir = Split-Path -Parent $file.Path
        if ($file.Path.StartsWith($peerPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            $violations.Add("$Name imports peer project settings: $($file.Path)")
        }
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='ProjectReference'][@Include]")) {
            $value = $item.GetAttribute('Include')
            $path = Resolve-ProjectPath $value $projectDir $fileDir
            if ($value -match "(?:^|[\\/])$Peer\.vcxproj$" -or
                ($path -and $path.StartsWith($peerPrefix, [StringComparison]::OrdinalIgnoreCase))) {
                $violations.Add("$Name ProjectReference -> $value ($($file.Path))")
            }
        }
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='Link' or local-name()='Lib']/*[local-name()='AdditionalDependencies' or local-name()='DelayLoadDLLs' or local-name()='AdditionalOptions']")) {
            if ($item.InnerText -match $peerBinary) {
                $violations.Add("$Name linker setting $($item.LocalName) -> $($Matches[0]) ($($file.Path))")
            }
        }
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='AdditionalIncludeDirectories' or (local-name()='Include' and parent::*[local-name()='CudaCompile'])]")) {
            foreach ($value in $item.InnerText -split ';') {
                $path = Resolve-ProjectPath $value $projectDir $fileDir
                if ((Test-RepoPath $path) -and -not $includeDirs.Contains($path)) { $includeDirs.Add($path) }
            }
        }
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='ForcedIncludeFiles']")) {
            foreach ($value in $item.InnerText -split ';' | Where-Object { $_ -and $_ -notmatch '^%\(' }) {
                $includes.Add($value)
            }
        }
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='ClCompile' or local-name()='CudaCompile' or local-name()='ClInclude'][@Include]")) {
            foreach ($value in $item.GetAttribute('Include') -split ';') {
                $path = Resolve-ProjectPath $value $projectDir $fileDir
                if (-not $path) { throw "Cannot resolve $Name production item '$value' in $($file.Path)" }
                if (-not (Test-RepoPath $path)) { continue }
                $pending.Enqueue($path)
                if ($item.LocalName -ne 'ClInclude') { ++$unitCount }
            }
        }
    }
    if (-not $unitCount) { throw "No repository production compile items in $project" }

    while ($pending.Count -or $includes.Count) {
        $includingPath = $project
        if ($includes.Count) {
            $includeNames = $includes.ToArray()
            $includes.Clear()
            $searchDirs = @($projectDir) + $includeDirs.ToArray()
        } else {
            $includingPath = $pending.Dequeue()
            if (-not $seen.Add($includingPath)) { continue }
            if ($includingPath.StartsWith($peerPrefix, [StringComparison]::OrdinalIgnoreCase)) {
                $violations.Add("$Name production item under peer module: $includingPath")
                continue
            }
            $text = Read-Source $includingPath
            $code = $cppTrivia.Replace($text, ' ')
            if ($code -cmatch $PeerApi) { $violations.Add("$Name uses peer API $($Matches[0]) in $includingPath") }
            if ($text -match "(?m)^[ \t]*#[ \t]*pragma[ \t]+comment\s*\([^\r\n]*$peerBinary" -or
                $text -match "\b(?:LoadLibrary|GetModuleHandle)(?:Ex)?[AW]?\s*\([^;]*?$peerBinary" -or
                $text -cmatch ('\bGetProcAddress\s*\([^;]*?"' + $PeerApi + '"')) {
                $violations.Add("$Name links or loads peer library in $includingPath")
            }
            $includeNames = @([regex]::Matches($text, '(?m)^[ \t]*#[ \t]*include[ \t]*[<"]([^>"\r\n]+)[>"]') |
                ForEach-Object { $_.Groups[1].Value })
            $searchDirs = @((Split-Path -Parent $includingPath)) + $includeDirs.ToArray()
        }
        foreach ($include in $includeNames) {
            $resolved = $null
            foreach ($dir in $searchDirs) {
                $candidate = Resolve-ProjectPath $include $dir $dir
                if ((Test-RepoPath $candidate) -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
                    $resolved = $candidate
                    break
                }
            }
            if (($resolved -and $resolved.StartsWith($peerPrefix, [StringComparison]::OrdinalIgnoreCase)) -or
                (-not $resolved -and [IO.Path]::GetFileName($include.Replace('/', $separator)) -eq $PeerHeader)) {
                $violations.Add("$Name includes peer header '$include' from $includingPath")
            } elseif ($resolved -and [IO.Path]::GetExtension($resolved) -match '^(?:\.(h|hh|hpp|hxx|inl|ipp|c|cc|cpp|cxx|cu|cuh))?$') {
                $pending.Enqueue($resolved)
            }
        }
    }
    Write-Host "[source] ${Name}: $unitCount compile items and $($seen.Count) production source/header files inspected."
}

function Find-Dumpbin {
    $command = Get-Command dumpbin.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $tool = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\dumpbin.exe' | Select-Object -First 1
        if ($LASTEXITCODE -eq 0 -and $tool) { return $tool }
    }
    throw 'dumpbin.exe not found. Run from a Visual Studio Developer PowerShell or install the MSVC tools.'
}

function Test-Binary([string]$Path, [string]$Name, [string]$Peer) {
    $binary = Get-Item -LiteralPath $Path
    if ($binary.PSIsContainer -or $binary.Name -ne "$Name.dll") { throw "Expected $Name.dll: $Path" }
    $report = & $dumpbin /nologo /imports $binary.FullName
    if ($LASTEXITCODE -ne 0 -or -not ($report -match '^\s*File Type:\s+DLL\s*$')) {
        throw "dumpbin did not read a DLL import table: $($binary.FullName)"
    }
    if ($report -match "^\s*$([regex]::Escape($Peer))\.dll\s*$") {
        $violations.Add("[binary] $($binary.FullName) imports $Peer.dll")
    } else {
        Write-Host "[binary] No $Peer.dll import in $($binary.FullName)"
    }
}

$fdkHeader = Join-Path $root 'FDKRecon/include/ReconApi.h'
$sliceHeader = Join-Path $root 'VolumeSlice/include/SliceApi.h'
foreach ($path in $fdkHeader, $sliceHeader) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Both module projects are required; missing $path" }
}
Test-Module FDKRecon VolumeSlice 'SliceApi.h' (Get-ApiPattern $sliceHeader Slice)
Test-Module VolumeSlice FDKRecon 'ReconApi.h' (Get-ApiPattern $fdkHeader Recon)
$appProject = Join-Path $root 'VGProMax/VGProMax.vcxproj'
if (Test-Path -LiteralPath $appProject -PathType Leaf) {
    $appReferences = @(foreach ($file in Get-ProjectFiles $appProject) {
        foreach ($item in $file.Xml.SelectNodes("//*[local-name()='ProjectReference'][@Include]")) {
            $item.GetAttribute('Include')
        }
    })
    Write-Host "[source] Application references (not restricted): $($appReferences -join ', ')"
}
if ($FdkDll -or $VolumeSliceDll) {
    $dumpbin = Find-Dumpbin
    if ($FdkDll) { Test-Binary $FdkDll FDKRecon VolumeSlice }
    if ($VolumeSliceDll) { Test-Binary $VolumeSliceDll VolumeSlice FDKRecon }
} else {
    Write-Host '[binary] Skipped: pass -FdkDll and/or -VolumeSliceDll to inspect built DLLs.'
}
if ($violations.Count) { throw ("Module boundary violations:`n  " + ($violations -join "`n  ")) }
Write-Host 'Module boundary checks passed.'
