<#
.SYNOPSIS
  One-click launcher & lifecycle manager for XIAO Pomodoro Control Room (v4.5).
.EXAMPLE
  .\scripts\xiao_launcher.ps1
  .\scripts\xiao_launcher.ps1 -WithMqttSim
  .\scripts\xiao_launcher.ps1 -Status
  .\scripts\xiao_launcher.ps1 -Stop
#>
param(
    [int]$Port = 8800,
    [string]$DeviceHost = "192.168.1.6",
    [switch]$WithMqttSim,
    [switch]$NoBrowser,
    [switch]$Stop,
    [switch]$Status
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$PioPython = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"
if (Test-Path $PioPython) {
    $PythonExe = $PioPython
} else {
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if (-not $cmd) {
        Write-Error "Python not found. Install Python 3.9+ or PlatformIO."
        exit 1
    }
    $PythonExe = $cmd.Source
}

function Test-LocalPortOpen([int]$TargetPort) {
    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $iar = $client.BeginConnect("127.0.0.1", $TargetPort, $null, $null)
        $ok = $iar.AsyncWaitHandle.WaitOne(350, $false)
        if ($ok -and $client.Connected) {
            $client.EndConnect($iar)
            return $true
        }
        return $false
    } catch {
        return $false
    } finally {
        $client.Close()
    }
}

function Find-XiaoProcesses {
    Get-CimInstance Win32_Process -Filter "Name LIKE 'python%'" | Where-Object {
        $_.CommandLine -and (
            $_.CommandLine -match "gateway[\\/]server\.py" -or
            $_.CommandLine -match "tools[\\/]mqtt_test_broker\.py"
        )
    }
}

if ($Status) {
    $gwUp = Test-LocalPortOpen $Port
    $mqttUp = Test-LocalPortOpen 1884
    Write-Host "XIAO Control Room (port $Port): $(if ($gwUp) { 'RUNNING' } else { 'STOPPED' })"
    Write-Host "MQTT Simulator UI (port 1884): $(if ($mqttUp) { 'RUNNING' } else { 'STOPPED' })"
    $procs = Find-XiaoProcesses
    if ($procs) {
        $procs | Select-Object ProcessId, CommandLine | Format-Table -AutoSize
    }
    exit 0
}

if ($Stop) {
    $procs = Find-XiaoProcesses
    if (-not $procs) {
        Write-Host "No running XIAO Gateway / MQTT simulator processes found."
        exit 0
    }
    foreach ($p in $procs) {
        Write-Host "Stopping PID $($p.ProcessId)..."
        Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue
    }
    Write-Host "Stopped."
    exit 0
}

$LogDir = Join-Path $RepoRoot "test-runs"
New-Item -ItemType Directory -Path $LogDir -Force | Out-Null

if (-not (Test-LocalPortOpen $Port)) {
    Write-Host "Starting XIAO Control Room Gateway on http://127.0.0.1:$Port/ ..."
    $gwArgs = @("gateway/server.py", "--port", "$Port", "--device-host", "$DeviceHost")
    Start-Process -FilePath $PythonExe -ArgumentList $gwArgs -WorkingDirectory $RepoRoot -WindowStyle Minimized | Out-Null
    $ready = $false
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 250
        if (Test-LocalPortOpen $Port) {
            $ready = $true
            break
        }
    }
    if (-not $ready) {
        Write-Error "Gateway failed to open port $Port."
        exit 1
    }
} else {
    Write-Host "XIAO Control Room Gateway is already running on http://127.0.0.1:$Port/"
}

if ($WithMqttSim) {
    if (-not (Test-LocalPortOpen 1884)) {
        Write-Host "Starting local MQTT Test Broker (1883) + HA Simulator UI (http://127.0.0.1:1884/) ..."
        Start-Process -FilePath $PythonExe -ArgumentList @("tools/mqtt_test_broker.py", "--mqtt-port", "1883", "--ui-port", "1884") -WorkingDirectory $RepoRoot -WindowStyle Minimized | Out-Null
        Start-Sleep -Milliseconds 600
    } else {
        Write-Host "MQTT Simulator UI is already running on http://127.0.0.1:1884/"
    }
}

if (-not $NoBrowser) {
    Start-Process "http://127.0.0.1:$Port/"
    if ($WithMqttSim) {
        Start-Process "http://127.0.0.1:1884/"
    }
}

Write-Host "Ready! Control Room: http://127.0.0.1:$Port/"
