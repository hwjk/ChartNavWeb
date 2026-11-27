param(
    [int[]]$Ports = @(),
    [string]$RulePrefix = "ChartNav Web"
)

$ErrorActionPreference = "Stop"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Administrator rights are required. Run Enable-ChartNavFirewall.cmd instead."
}

$root = Split-Path $PSScriptRoot -Parent
$configPath = Join-Path $root "Data\config.json"
$wanted = @()
if ($Ports.Count -gt 0) {
    $wanted = $Ports
} elseif (Test-Path $configPath) {
    try {
        $config = Get-Content -Raw -Encoding UTF8 $configPath | ConvertFrom-Json
        if ($config.port) { $wanted += [int]$config.port }
        if ($config.https_port) { $wanted += [int]$config.https_port }
    } catch {
        Write-Warning "Could not read Data/config.json; using default ports."
    }
}
if ($wanted.Count -eq 0) { $wanted = @(8091, 8443) }
$wanted = $wanted | Sort-Object -Unique

Get-NetFirewallRule -DisplayName "$RulePrefix*" -ErrorAction SilentlyContinue |
    Remove-NetFirewallRule

foreach ($port in $wanted) {
    if ($port -lt 1 -or $port -gt 65535) { continue }
    New-NetFirewallRule `
        -DisplayName "$RulePrefix TCP $port" `
        -Direction Inbound `
        -Action Allow `
        -Protocol TCP `
        -LocalPort $port `
        -Profile Private,Domain `
        -RemoteAddress LocalSubnet `
        -Description "ChartNav Web on the local network only; public networks stay blocked." `
        | Out-Null
    Write-Host "Allowed TCP $port for private/domain networks, local subnet only."
}

Write-Host ""
Write-Host "Done. Windows Firewall stays on; nothing is exposed to the public network."
Write-Host "Run Disable-ChartNavFirewall.cmd to remove these rules."