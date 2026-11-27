param([string]$RulePrefix = "ChartNav Web")

$ErrorActionPreference = "Stop"
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$admin = (New-Object Security.Principal.WindowsPrincipal($identity)).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) {
    throw "Administrator rights are required. Run Disable-ChartNavFirewall.cmd instead."
}

$rules = Get-NetFirewallRule -DisplayName "$RulePrefix*" -ErrorAction SilentlyContinue
if (-not $rules) {
    Write-Host "No ChartNav Web firewall rules found."
    return
}
$rules | Remove-NetFirewallRule
Write-Host "Removed ChartNav Web firewall rules."