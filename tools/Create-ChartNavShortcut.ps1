param([string]$Location = "")

$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Location) {
    $Location = [Environment]::GetFolderPath('Desktop')
}
$lnkPath = Join-Path $Location 'ChartNav Web.lnk'

$shell = New-Object -ComObject WScript.Shell
$shortcut = $shell.CreateShortcut($lnkPath)
$shortcut.TargetPath = Join-Path $env:SystemRoot 'System32\wscript.exe'
$shortcut.Arguments = '"' + (Join-Path $tools 'Open-ChartNav.vbs') + '"'
$shortcut.WorkingDirectory = $tools
$icon = Join-Path $tools 'chartnav.ico'
if (Test-Path -LiteralPath $icon) {
    $shortcut.IconLocation = $icon + ',0'
} else {
    $shortcut.IconLocation = (Join-Path $env:SystemRoot 'System32\SHELL32.dll') + ',13'
}
$shortcut.Description = 'ChartNav Web - start the server and open the page'
$shortcut.Hotkey = 'CTRL+ALT+C'
$shortcut.Save()

Write-Host ""
Write-Host "  Shortcut created: $lnkPath"
Write-Host "  Hotkey: Ctrl+Alt+C"
Write-Host ""