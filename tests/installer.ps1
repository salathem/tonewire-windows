# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

# Installs, uses, updates and removes Tonewire for real. It needs administrator rights and changes Windows:
# run it only on a computer you can throw away. GitHub runs it on fresh ones for every change.
#   tests\installer.ps1 -Setup build\Tonewire-2.5.0-setup.exe -Tools build -ThisComputerIsDisposable
param(
    [Parameter(Mandatory)][string]$Setup,
    [Parameter(Mandatory)][string]$Tools,
    [switch]$ThisComputerIsDisposable
)
$ErrorActionPreference = 'Stop'
if (-not $ThisComputerIsDisposable) { throw 'This test changes Windows. Read the first lines of this file.' }

$Setup = (Resolve-Path $Setup).Path
$Tools = (Resolve-Path $Tools).Path
$Folder = "$env:ProgramFiles\Tonewire"
$Class = '{C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}'
$ClassKey = "HKLM:\SOFTWARE\Classes\CLSID\$Class"
$RunKey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run'
$AppKey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{0F4B7C52-6B0E-4C36-9A0D-3E9B5D1C7A84}_is1'
$Menu = "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Tonewire.lnk"
$Settings = "$env:LOCALAPPDATA\Tonewire"
$script:Failed = 0

function Check([string]$What, [bool]$Good, $Seen = '') {
    if ($Good) { "PASS  $What" } else { "FAIL  $What  $Seen"; $script:Failed++ }
}
function Invoke-Setup([string]$File, [string[]]$More = @()) {
    $Log = Join-Path $Tools ("setup-" + [guid]::NewGuid().ToString('N').Substring(0, 6) + '.log')
    $Quiet = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=`"$Log`"") + $More
    $Process = Start-Process $File -ArgumentList $Quiet -PassThru
    if (-not $Process.WaitForExit(120000)) { $Process.Kill(); throw "$File hangs" }
    $script:LastLog = $Log
    $Process.ExitCode
}
function Get-Running { @(Get-Process Tonewire -ErrorAction SilentlyContinue | Where-Object Path -eq "$Folder\Tonewire.exe") }
function Wait-Until([scriptblock]$Condition, [int]$Seconds = 20) {
    for ($i = 0; $i -lt $Seconds * 5; $i++) { if (& $Condition) { return $true }; Start-Sleep -Milliseconds 200 }
    $false
}
function Get-Value([string]$Key, [string]$Name) { (Get-ItemProperty $Key -ErrorAction SilentlyContinue).$Name }

function Test-Installed([string]$When) {
    Check "${When}: program and driver are there" ((Test-Path "$Folder\Tonewire.exe") -and (Test-Path "$Folder\Tonewire_asio.dll"))
    Check "${When}: licenses are there" ((Get-ChildItem "$Folder\licenses").Count -eq 3)
    Check "${When}: driver class" ((Get-Value "$ClassKey\InprocServer32" '(default)') -eq "$Folder\Tonewire_asio.dll")
    Check "${When}: list of ASIO drivers" ((Get-Value 'HKLM:\SOFTWARE\ASIO\Tonewire' 'CLSID') -eq $Class)
    Check "${When}: starts with Windows" ((Get-Value $RunKey 'Tonewire') -eq "`"$Folder\Tonewire.exe`" --hidden")
    Check "${When}: start menu" (Test-Path $Menu)
    $Version = (Get-Item "$Folder\Tonewire.exe").VersionInfo.ProductVersion
    Check "${When}: list of apps shows version $Version" ((Get-Value $AppKey 'DisplayVersion') -eq $Version)
    $Rules = @(Get-NetFirewallRule -DisplayName 'Tonewire' -ErrorAction SilentlyContinue)
    Check "${When}: exactly one firewall rule" ($Rules.Count -eq 1) $Rules.Count
    if ($Rules.Count -eq 1) {
        $Port = $Rules[0] | Get-NetFirewallPortFilter
        $Program = ($Rules[0] | Get-NetFirewallApplicationFilter).Program
        $From = ($Rules[0] | Get-NetFirewallAddressFilter).RemoteAddress
        $Ports = ($Port.LocalPort | ForEach-Object { [int]$_ } | Sort-Object) -join ','
        Check "${When}: rule only for Tonewire" ($Program -eq "$Folder\Tonewire.exe") $Program
        Check "${When}: rule only for these UDP ports" ($Port.Protocol -eq 'UDP' -and $Ports -eq '319,320,5004,9875') "$($Port.Protocol) $Ports"
        Check "${When}: rule only from the local network, only in" ($From -eq 'LocalSubnet' -and $Rules[0].Direction -eq 'Inbound') $From
    }
    Check "${When}: it runs" (Wait-Until { (Get-Running).Count -eq 2 }) (Get-Running).Count
}

# Leftovers of a version before 2.5, which came with a script.
New-Item -ItemType Directory -Force $Folder, $Settings | Out-Null
'old' | Set-Content "$Folder\einrichten.ps1"
'old' | Set-Content "$Folder\Entfernen.cmd"
New-NetFirewallRule -Name 'Tonewire' -DisplayName 'Tonewire' -Direction Inbound -Action Allow -Protocol UDP -LocalPort 5004, 5006 `
    -Program "$Folder\Tonewire.exe" | Out-Null

Check 'installs' ((Invoke-Setup $Setup) -eq 0)
Test-Installed 'new'
Check 'nothing left of the old script' (-not (Test-Path "$Folder\einrichten.ps1") -and -not (Test-Path "$Folder\Entfernen.cmd"))

# A stream inside this computer: does the installed driver give an audio program every sample?
# The app takes over the settings as soon as the file changes.
@'
[Interface]
Ready=1
Name=Test
Channels=2
Adapter=127.0.0.1
BufferMs=100
[Receive1]
Name=Source
Group=239.77.0.1
Port=5004
Channels=2
First=1
Format=L24
'@ | Set-Content "$Settings\Tonewire.ini" -Encoding Unicode
Start-Sleep 5
$Source = Start-Process "$Tools\source.exe" '--iface 127.0.0.1 --group 239.77.0.1 --port 5004 --pattern --seconds 60' -PassThru -WindowStyle Hidden
Start-Sleep 5
$Text = & "$Tools\host.exe" "$Folder\Tonewire_asio.dll" $Class --seconds 15 --pattern
$Text
$Good = [regex]::Match(($Text -join "`n"), 'Pattern: (\d+) samples')
Check 'an audio program gets the sound through the installed driver' ($Good.Success -and [int]$Good.Groups[1].Value -gt 300000) $Good.Value

Check 'updates while it runs and receives' ((Invoke-Setup $Setup) -eq 0)
Test-Installed 'updated'
Check 'the settings stay' ((Get-Content "$Settings\Tonewire.ini" -Raw) -match 'Group=239\.77\.0\.1')

$Uninstaller = "$Folder\unins000.exe"
$Busy = Start-Process "$Tools\host.exe" "`"$Folder\Tonewire_asio.dll`" $Class --seconds 40" -PassThru -WindowStyle Hidden
Start-Sleep 3
[void](Invoke-Setup $Uninstaller)
Check 'does not remove anything while an audio program uses the driver' ((Test-Path "$Folder\Tonewire_asio.dll") -and (Get-Running).Count -eq 2)
$Busy, $Source | ForEach-Object { if (-not $_.HasExited) { $_.Kill(); $_.WaitForExit() } }

[void](Invoke-Setup $Uninstaller)
[void](Wait-Until { -not (Test-Path $Folder) })
Check 'removed: folder' (-not (Test-Path $Folder)) (Get-ChildItem $Folder -Recurse -ErrorAction SilentlyContinue)
Check 'removed: driver class' (-not (Test-Path $ClassKey))
Check 'removed: list of ASIO drivers' (-not (Test-Path 'HKLM:\SOFTWARE\ASIO\Tonewire'))
Check 'removed: start with Windows' ($null -eq (Get-Value $RunKey 'Tonewire'))
Check 'removed: start menu' (-not (Test-Path $Menu))
Check 'removed: list of apps' (-not (Test-Path $AppKey))
Check 'removed: firewall rule' (-not (Get-NetFirewallRule -DisplayName 'Tonewire' -ErrorAction SilentlyContinue))
Check 'removed: nothing runs any more' (-not (Get-Process Tonewire -ErrorAction SilentlyContinue))
Check 'the settings of the user stay' (Test-Path "$Settings\Tonewire.ini")

if ($script:Failed) { "$($script:Failed) failed"; exit 1 }
'All passed'
