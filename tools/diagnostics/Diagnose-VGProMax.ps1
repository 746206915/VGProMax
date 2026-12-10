$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'VGProMax.exe'
$dir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'VGProMax\Diagnostics'
$run = (Get-Date -Format yyyyMMdd-HHmmss) + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
$stage = Join-Path $dir "$run.stage"
$report = Join-Path $dir "$run.txt"
function Log($text) { $writer.WriteLine([string]$text) }
function Events($start, $childId) {
    $count = 0
    foreach ($source in 'Application Error','Windows Error Reporting') {
        $id = if ($source -eq 'Application Error') { 1000 } else { 1001 }
        try {
            Get-WinEvent -FilterHashtable @{LogName='Application';ProviderName=$source;Id=$id;StartTime=$start;EndTime=(Get-Date)} | ForEach-Object {
                $fields = @{}
                foreach ($item in ([xml]$_.ToXml()).Event.EventData.Data) { $fields[[string]$item.Name] = $item.InnerText }
                $keep = $false
                if ($id -eq 1000 -and $fields.AppPath -eq $exe) {
                    $keep = ([long]$fields.ProcessId -eq $childId)
                } elseif ($id -eq 1001 -and $fields.P1 -eq 'VGProMax.exe' -and $fields.EventName -in 'APPCRASH','BEX64','BEX') {
                    $keep = ($faultReport -and $fields.ReportId -eq $faultReport)
                }
                if ($keep -and $count -lt 6) {
                    if ($id -eq 1000) { $faultReport = $fields.IntegratorReportId }
                    $detail = @($fields.ModuleName,$fields.ExceptionCode,$fields.FaultingOffset,$fields.EventName) | Where-Object { $_ -match '^[a-zA-Z0-9_.-]{1,80}$' }
                    Log "Event: $source $id $($detail -join ' ')"
                    $count++
                }
            }
        } catch { if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { Log "Events unavailable: $source" } }
    }
    if (!$count) { Log 'No correlated event observed in launch window.' }
}
try {
    [void][IO.Directory]::CreateDirectory($dir)
    $writer = [IO.StreamWriter]::new($report,$false,[Text.Encoding]::UTF8)
    $writer.AutoFlush = $true
    Write-Host "Report: $report"
    Log "VGProMax startup diagnostic $run"
    Log "Windows: $([Environment]::OSVersion.Version); OS64=$([Environment]::Is64BitOperatingSystem)"
    try {
        $cards = @(Get-CimInstance Win32_VideoController -Property Name,DriverVersion -OperationTimeoutSec 5 | Select-Object -First 8)
        if (!$cards.Count) { Log 'GPU unavailable' }
        foreach ($card in $cards) { Log "GPU: $($card.Name) driver=$($card.DriverVersion)" }
    } catch { Log 'GPU unavailable' }
    $missing = foreach ($name in 'VGProMax.exe','Qt6Core.dll','Qt6Gui.dll','Qt6Widgets.dll','platforms\qwindows.dll','qt.conf','msvcp140.dll','msvcp140_1.dll','msvcp140_2.dll','vcruntime140.dll','vcruntime140_1.dll') {
        if (![IO.File]::Exists((Join-Path $PSScriptRoot $name))) { $name }
    }
    if ($missing) { Log "Missing core files: $($missing -join ', ')" } else { Log 'Missing core files: none' }
    if (![IO.File]::Exists($exe)) { Log 'Not launched: executable missing'; return }
    try {
        $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($exe))
        try {
            if ($reader.ReadUInt16() -ne 0x5a4d) { throw 'MZ' }
            $reader.BaseStream.Position = 60
            $reader.BaseStream.Position = $reader.ReadUInt32()
            if ($reader.ReadUInt32() -ne 0x4550) { throw 'PE' }
            $machine = $reader.ReadUInt16(); Log ('EXE machine=0x{0:X4} x64={1}' -f $machine,($machine -eq 0x8664))
        } finally { $reader.Dispose() }
    } catch { Log 'EXE machine unavailable' }
    $info = [Diagnostics.ProcessStartInfo]::new($exe)
    $info.UseShellExecute = $false
    $info.WorkingDirectory = $PSScriptRoot
    $info.EnvironmentVariables['VGPRO_STARTUP_LOG'] = $stage
    $start = Get-Date
    Log "Launch: $($start.ToString('o'))"
    Write-Host 'If the app stays open, close its window normally. Keep this console open.'
    try { $child = [Diagnostics.Process]::Start($info) } catch {
        $cause = $_.Exception.GetBaseException(); Log "Not launched: $($cause.GetType().Name) Win32=$($cause.NativeErrorCode)"; return
    }
    Log "Started PID=$($child.Id); waiting for exit"
    $child.WaitForExit(); Log ('Exit: {0} (0x{0:X8})' -f $child.ExitCode)
    try { if ([IO.File]::Exists($stage)) {
        $accepted = 0
        foreach ($line in (Get-Content -LiteralPath $stage -TotalCount 64 -Encoding UTF8)) {
            if ($line -cmatch '^(?:stage[=: ]+)?([A-Za-z][A-Za-z0-9_.:-]{0,79})$') { Log "Stage: $($Matches[1])"; $accepted++ }
        }
        Log "Accepted stage markers: $accepted"
    } else { Log 'No stage file observed' } } catch { Log 'Stage file unavailable' }
    Start-Sleep -Seconds 2
    Events $start $child.Id
} catch {
    if ($writer) { Log "Diagnostic incomplete: $($_.Exception.GetType().Name)" } else { Write-Host 'Cannot create local report.' }
} finally {
    if ($child) { $child.Dispose() }
    if ([IO.File]::Exists($stage)) { Remove-Item -LiteralPath $stage -ErrorAction SilentlyContinue }
    if ($writer) { $writer.Dispose(); Write-Host "Send only: $report" }
}
