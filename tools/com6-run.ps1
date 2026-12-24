param([string]$Cmd, [string]$Marker = "DONE_X", [int]$TimeoutMs = 10000)
# Runs a shell command on the phone's COM6 console and prints output until $Marker is seen.
$p = New-Object System.IO.Ports.SerialPort COM6,115200,None,8,one
$p.ReadTimeout = 500; $p.WriteTimeout = 2000; $p.DtrEnable = $true; $p.RtsEnable = $true
$p.Open(); Start-Sleep -Milliseconds 300; $p.Write("`n"); Start-Sleep -Milliseconds 200; $p.DiscardInBuffer()
$split = $Marker.Substring(0, 2) + "'" + "'" + $Marker.Substring(2)
$p.WriteLine("$Cmd; echo '$split'")
$sb = New-Object System.Text.StringBuilder
$sw = [System.Diagnostics.Stopwatch]::StartNew()
while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
  try { $line = $p.ReadLine(); [void]$sb.AppendLine($line); if ($line -match "^$Marker") { break } } catch { Start-Sleep -Milliseconds 100 }
}
$p.Close()
Write-Output $sb.ToString()
