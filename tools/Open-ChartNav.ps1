param([switch]$PrintUrl)

$ErrorActionPreference = 'SilentlyContinue'
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $tools
$startPort = 8091

$configPath = Join-Path $root 'Data\config.json'
if (Test-Path -LiteralPath $configPath) {
    try {
        $config = Get-Content -LiteralPath $configPath -Raw -Encoding UTF8 | ConvertFrom-Json
        $configured = 0
        if ([int]::TryParse([string]$config.port, [ref]$configured) -and
            $configured -ge 1 -and $configured -le 65535) {
            $startPort = $configured
        }
    } catch {
    }
}

function Test-ChartNavPort([int]$port) {
    $client = New-Object System.Net.Sockets.TcpClient
    try {
        $pending = $client.BeginConnect('127.0.0.1', $port, $null, $null)
        if (-not $pending.AsyncWaitHandle.WaitOne(120)) {
            return $false
        }
        $client.EndConnect($pending)
    } catch {
        return $false
    } finally {
        $client.Close()
    }
    try {
        $response = Invoke-WebRequest -UseBasicParsing -TimeoutSec 2 `
            -Uri ("http://127.0.0.1:{0}/api/security" -f $port)
        return ($response.StatusCode -eq 200 -and $response.Content -match 'firewallPorts')
    } catch {
        return $false
    }
}

function Find-ChartNavUrl {
    for ($offset = 0; $offset -lt 20; $offset++) {
        $port = $startPort + $offset
        if ($port -gt 65535) {
            break
        }
        if (Test-ChartNavPort $port) {
            return "http://127.0.0.1:$port/"
        }
    }
    return $null
}

# The server owns a real console window (conhost or Windows Terminal). Find it
# by its title, because the console may be hosted by a different process.
function Show-ChartNavServerWindow {
    $proc = $null
    for ($attempt = 0; $attempt -lt 15 -and -not $proc; $attempt++) {
        $proc = Get-Process | Where-Object {
            $_.MainWindowHandle -ne 0 -and $_.MainWindowTitle -eq 'ChartNav Web Server'
        } | Select-Object -First 1
        if (-not $proc) {
            Start-Sleep -Milliseconds 100
        }
    }
    if (-not $proc) {
        return
    }
    try {
        if (-not ('ChartNav.NativeMethods' -as [type])) {
            Add-Type -Namespace ChartNav -Name NativeMethods -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern bool ShowWindowAsync(System.IntPtr hWnd, int nCmdShow);
[System.Runtime.InteropServices.DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr hWnd);
'@
        }
        [ChartNav.NativeMethods]::ShowWindowAsync($proc.MainWindowHandle, 9) | Out-Null
        [ChartNav.NativeMethods]::SetForegroundWindow($proc.MainWindowHandle) | Out-Null
    } catch {
    }
}

$target = Find-ChartNavUrl

if (-not $target) {
    $server = Join-Path $tools 'chartnav_serve.exe'
    if (Test-Path -LiteralPath $server) {
        Start-Process -FilePath $server -ArgumentList '--no-browser' `
            -WorkingDirectory $tools -WindowStyle Normal | Out-Null
        for ($attempt = 0; $attempt -lt 40 -and -not $target; $attempt++) {
            Start-Sleep -Milliseconds 250
            $target = Find-ChartNavUrl
        }
    }
}

if (-not $target) {
    if ($PrintUrl) {
        Write-Output 'not-running'
        exit 1
    }
    Add-Type -AssemblyName System.Windows.Forms
    [System.Windows.Forms.MessageBox]::Show(
        "ChartNav Web server could not be started.`n`nCheck that tools\chartnav_serve.exe exists, then see Data\chartnav-serve.log for details.",
        "ChartNav Web", "OK", "Warning") | Out-Null
    exit 1
}

if ($PrintUrl) {
    Write-Output $target
    exit 0
}

Show-ChartNavServerWindow
Start-Process $target
exit 0