param([string]$Files = "", [switch]$Reboot)
# Usage: com6-push.ps1 -Files "local1=>remote1|local2=>remote2" [-Reboot]
function Send-GzipFileCom6([System.IO.Ports.SerialPort]$port, [string]$localPath, [string]$remotePath) {
  $raw = [System.IO.File]::ReadAllBytes($localPath)
  $sha = (Get-FileHash -Path $localPath -Algorithm SHA256).Hash.ToLower()
  $ms = New-Object System.IO.MemoryStream
  $gz = New-Object System.IO.Compression.GZipStream($ms, [System.IO.Compression.CompressionMode]::Compress)
  $gz.Write($raw, 0, $raw.Length); $gz.Close()
  $b64 = [Convert]::ToBase64String($ms.ToArray())
  $port.DiscardInBuffer()
  $port.WriteLine("/compat/bin/busybox rm -f /compat/_up.gz.b64")
  Start-Sleep -Milliseconds 120
  for ($off = 0; $off -lt $b64.Length; $off += 120) {
    $len = [Math]::Min(120, $b64.Length - $off)
    $port.WriteLine("/compat/bin/busybox printf '%s' '" + $b64.Substring($off, $len) + "'>>/compat/_up.gz.b64")
    Start-Sleep -Milliseconds 30
    $null = $port.ReadExisting()
  }
  Start-Sleep -Milliseconds 300
  $port.DiscardInBuffer()
  $port.WriteLine("/compat/bin/busybox base64 -d /compat/_up.gz.b64 | /compat/bin/busybox gzip -dc > ${remotePath}.new && /compat/bin/busybox chmod 0755 ${remotePath}.new && /compat/bin/busybox mv -f ${remotePath}.new ${remotePath} && /compat/bin/busybox rm -f /compat/_up.gz.b64 && /compat/bin/busybox sha256sum ${remotePath}; echo 'GZ''_OK'")
  $got = ""
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  while ($sw.ElapsedMilliseconds -lt 8000) {
    try { $line = $port.ReadLine(); if ($line -match '([0-9a-f]{64})') { $got = $Matches[1] }; if ($line -match '^GZ_OK') { break } } catch { Start-Sleep -Milliseconds 80 }
  }
  Write-Host "$remotePath match=$($got -eq $sha)"
  if ($got -ne $sha) { throw "SHA256 mismatch for $remotePath" }
}
$p = New-Object System.IO.Ports.SerialPort COM6,115200,None,8,one
$p.ReadTimeout = 500; $p.WriteTimeout = 2000; $p.DtrEnable = $true; $p.RtsEnable = $true
$p.Open(); Start-Sleep -Milliseconds 300; $p.Write("`n"); Start-Sleep -Milliseconds 150
foreach ($f in ($Files -split '\|')) {
  if (-not $f) { continue }
  $parts = $f -split '=>'
  if ($parts.Count -ne 2 -or $parts[1] -notmatch '^/[A-Za-z0-9_./-]+$') { throw "Bad file spec: $f" }
  Send-GzipFileCom6 $p $parts[0].Trim() $parts[1].Trim()
}
if ($Reboot) { $p.WriteLine("/compat/bin/busybox sync; /system/bin/begetctl reboot bootloader 2>&1"); Start-Sleep -Seconds 2 }
$p.Close()
