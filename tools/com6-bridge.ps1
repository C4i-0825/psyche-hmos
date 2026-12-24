param([string]$PortName = "COM6", [int]$TcpPort = 45678)
# Keeps COM6 open permanently (no DTR drop / tty hangup) and exposes it on 127.0.0.1:$TcpPort.
# Survives USB re-enumeration (reboot / fastboot -> boot) by reopening COM6 on error.
$ErrorActionPreference = "Stop"
function Open-PhonePort {
  while ($true) {
    try {
      $names = [System.IO.Ports.SerialPort]::GetPortNames()
      if ($names -contains $PortName) {
        $p = New-Object System.IO.Ports.SerialPort $PortName,115200,None,8,one
        $p.ReadTimeout = 50
        $p.WriteTimeout = 1000
        $p.DtrEnable = $true
        $p.RtsEnable = $true
        $p.Open()
        return $p
      }
    } catch {}
    Start-Sleep -Milliseconds 300
  }
}
$port = Open-PhonePort
$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $TcpPort)
$listener.Start()
Write-Host "bridge listening on 127.0.0.1:$TcpPort -> $PortName"
$client = $null
$stream = $null
$buf = New-Object byte[] 8192
while ($true) {
  try {
    if ($null -eq $port -or -not $port.IsOpen) { $port = Open-PhonePort }
    if ($listener.Pending()) {
      if ($null -ne $client) { try { $client.Close() } catch {} }
      $client = $listener.AcceptTcpClient()
      $client.NoDelay = $true
      $stream = $client.GetStream()
    }
    if ($null -ne $client) {
      $sock = $client.Client
      if ($null -eq $sock -or ($sock.Poll(0, [System.Net.Sockets.SelectMode]::SelectRead) -and $sock.Available -eq 0)) {
        try { $client.Close() } catch {}
        $client = $null; $stream = $null
      }
    }
    if ($null -ne $stream) {
      while ($stream.DataAvailable) {
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -gt 0) { $port.Write($buf, 0, $n) }
      }
    }
    $n = $port.BytesToRead
    if ($n -gt 0) {
      $want = [Math]::Min($n, $buf.Length)
      $got = $port.Read($buf, 0, $want)
      if ($null -ne $stream -and $got -gt 0) { $stream.Write($buf, 0, $got) }
    }
  } catch {
    # Serial device dropped (reboot) or stream error: close and reopen on next iteration.
    if ($null -ne $port) { try { $port.Close() } catch {} }
    $port = $null
    if ($null -ne $client) { try { $client.Close() } catch {} }
    $client = $null; $stream = $null
    Start-Sleep -Milliseconds 300
  }
  Start-Sleep -Milliseconds 5
}
