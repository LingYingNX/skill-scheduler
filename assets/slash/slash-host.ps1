param(
  [int]$Port = 9229,
  [string]$ScriptPath
)

$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
if (-not $ScriptPath) { $ScriptPath = Join-Path $here "slash-skills.js" }
$logPath = Join-Path $here "slash-host.log"

function Write-Log([string]$msg) {
  $line = "[{0}] {1}" -f (Get-Date).ToString("yyyy-MM-dd HH:mm:ss"), $msg
  try { Add-Content -LiteralPath $logPath -Value $line -Encoding UTF8 } catch { }
}

function Get-Payload() {
  if (-not (Test-Path -LiteralPath $ScriptPath)) { throw "payload missing: $ScriptPath" }
  return [System.IO.File]::ReadAllText($ScriptPath, [System.Text.Encoding]::UTF8)
}

function Test-CdpPort([int]$timeoutMs) {
  $c = New-Object System.Net.Sockets.TcpClient
  try {
    $t = $c.BeginConnect("127.0.0.1", $Port, $null, $null)
    if (-not $t.AsyncWaitHandle.WaitOne($timeoutMs)) { return $false }
    $c.EndConnect($t)
    return $true
  } catch {
    return $false
  } finally {
    $c.Close()
  }
}

function Find-PageTarget() {
  if (-not (Test-CdpPort 300)) { return $null }
  try {
    $list = Invoke-RestMethod -Uri ("http://127.0.0.1:" + $Port + "/json/list") -TimeoutSec 3
  } catch { return $null }
  foreach ($t in @($list)) {
    if ($t.type -eq "page" -and $t.url -like "app://-*" -and $t.webSocketDebuggerUrl) { return $t }
  }
  return $null
}

class CdpSession {
  [System.Net.WebSockets.ClientWebSocket]$Ws
  [int]$NextId = 0

  [void] Connect([string]$url) {
    $this.Ws = New-Object System.Net.WebSockets.ClientWebSocket
    $this.Ws.Options.KeepAliveInterval = [TimeSpan]::FromSeconds(15)
    $ct = [System.Threading.CancellationToken]::None
    $task = $this.Ws.ConnectAsync([Uri]$url, $ct)
    if (-not $task.Wait(10000)) { try { $this.Ws.Abort() } catch { }; throw "connect timeout" }
    if ($this.Ws.State -ne [System.Net.WebSockets.WebSocketState]::Open) { throw ("connect failed: " + $this.Ws.State) }
  }

  [void] SendRaw([string]$json) {
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($json)
    $seg = New-Object "System.ArraySegment[byte]" -ArgumentList @(, $bytes)
    $cts = New-Object System.Threading.CancellationTokenSource
    $cts.CancelAfter(20000)
    try {
      $t = $this.Ws.SendAsync($seg, [System.Net.WebSockets.WebSocketMessageType]::Text, $true, $cts.Token)
      $t.Wait()
    } catch {
      try { $this.Ws.Abort() } catch { }
      throw ("send failed: " + $_.Exception.Message)
    } finally {
      $cts.Dispose()
    }
  }

  [string] ReceiveMessage([int]$timeoutMs) {
    $sb = New-Object System.Text.StringBuilder
    while ($true) {
      $buf = New-Object byte[] 65536
      $seg = New-Object "System.ArraySegment[byte]" -ArgumentList @(, $buf)
      $cts = New-Object System.Threading.CancellationTokenSource
      $cts.CancelAfter($timeoutMs)
      try {
        $task = $this.Ws.ReceiveAsync($seg, $cts.Token)
        $task.Wait()
        $res = $task.Result
      } catch {
        try { $this.Ws.Abort() } catch { }
        throw ("receive failed: " + $_.Exception.Message)
      } finally {
        $cts.Dispose()
      }
      if ($res.MessageType -eq [System.Net.WebSockets.WebSocketMessageType]::Close) { return $null }
      [void]$sb.Append([System.Text.Encoding]::UTF8.GetString($buf, 0, $res.Count))
      if ($res.EndOfMessage) { break }
    }
    return $sb.ToString()
  }

  [string] Send([string]$method, $params) {
    $this.NextId = $this.NextId + 1
    $id = $this.NextId
    $payload = @{ id = $id; method = $method }
    if ($null -ne $params) { $payload["params"] = $params }
    $json = $payload | ConvertTo-Json -Depth 12 -Compress
    $this.SendRaw($json)
    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
      $raw = $this.ReceiveMessage(5000)
      if ($null -eq $raw) { continue }
      if ($raw.StartsWith('{"id":' + $id + ',')) { return $raw }
    }
    throw ("CDP timeout: " + $method)
  }

  [void] Close() {
    try { if ($this.Ws) { $this.Ws.Dispose() } } catch { }
  }
}

function Invoke-Evaluate($cdp, [string]$expression) {
  $params = @{ expression = $expression; returnByValue = $true; awaitPromise = $true }
  $raw = $cdp.Send("Runtime.evaluate", $params)
  $obj = $raw | ConvertFrom-Json
  if ($obj.PSObject.Properties.Name -contains "error") { throw ("CDP error: " + $raw) }
  if ($obj.result.exceptionDetails) {
    $detail = $obj.result.exceptionDetails.text
    if ($obj.result.exceptionDetails.exception -and $obj.result.exceptionDetails.exception.description) {
      $detail = $obj.result.exceptionDetails.exception.description
    }
    throw ("JS error: " + $detail)
  }
  return $obj.result.result
}

# Replace an older host so upgrades and restarts load this script
try {
  $selfPath = $PSCommandPath
  Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" |
    Where-Object {
      $_.ProcessId -ne $PID -and $_.CommandLine -and
      $_.CommandLine.Contains($selfPath)
    } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
} catch { }
Start-Sleep -Milliseconds 300

$mutex = New-Object System.Threading.Mutex($false, "CodexSlashSkillsHost")
if (-not $mutex.WaitOne(0)) { exit }

$flagDir = Join-Path $env:LOCALAPPDATA "CodexSlashSkills"
if (-not $env:LOCALAPPDATA) { $flagDir = Join-Path $env:USERPROFILE "AppData\Local\CodexSlashSkills" }
$flagPath = Join-Path $flagDir "disabled"
$refreshPath = Join-Path $flagDir "refresh"

while ($true) {
  $target = Find-PageTarget
  if (-not $target) { Start-Sleep -Seconds 2; continue }
  $cdp = $null
  $scriptId = $null
  $reinstallPending = $false
  try {
    $payload = Get-Payload
    $expectedVersion = $null
    if ($payload -match 'var VERSION = "([^"]+)"') { $expectedVersion = $Matches[1] }
    $cdp = New-Object CdpSession
    $cdp.Connect($target.webSocketDebuggerUrl)
    if (-not (Test-Path -LiteralPath $flagPath)) {
      $reg = $cdp.Send("Page.addScriptToEvaluateOnNewDocument", @{ source = $payload })
      $scriptId = ($reg | ConvertFrom-Json).result.identifier
    }
    while ($true) {
      $probe = Invoke-Evaluate $cdp "JSON.stringify({v:(window.__codexSlashSkills||{}).version||null})"
      $probeState = $probe.value | ConvertFrom-Json
      $active = $null -ne $probeState.v
      if ($active -and $expectedVersion -and $probeState.v -ne $expectedVersion) { $active = $false }
      if (Test-Path -LiteralPath $flagPath) {
        if ($active) {
          [void](Invoke-Evaluate $cdp "(()=>{try{if(window.__codexSlashSkills&&window.__codexSlashSkills.uninstall)window.__codexSlashSkills.uninstall()}catch(e){};delete window.__codexSlashSkills;return true})()")
          Write-Log "disabled by flag"
        }
        $reinstallPending = $false
        if (Test-Path -LiteralPath $refreshPath) { Remove-Item -LiteralPath $refreshPath -Force -ErrorAction SilentlyContinue }
        if ($scriptId) {
          try { [void]$cdp.Send("Page.removeScriptToEvaluateOnNewDocument", @{ identifier = $scriptId }) } catch { }
          $scriptId = $null
        }
      } else {
        $refresh = Test-Path -LiteralPath $refreshPath
        $needInstall = (-not $active) -or $refresh -or $reinstallPending
        if ($needInstall) {
          $wasActive = $active
          if ($active) {
            [void](Invoke-Evaluate $cdp "(()=>{try{if(window.__codexSlashSkills&&window.__codexSlashSkills.uninstall)window.__codexSlashSkills.uninstall()}catch(e){};delete window.__codexSlashSkills;return true})()")
          }
          if ($scriptId) {
            try { [void]$cdp.Send("Page.removeScriptToEvaluateOnNewDocument", @{ identifier = $scriptId }) } catch { }
            $scriptId = $null
          }
          $reg = $cdp.Send("Page.addScriptToEvaluateOnNewDocument", @{ source = $payload })
          $scriptId = ($reg | ConvertFrom-Json).result.identifier
          [void](Invoke-Evaluate $cdp $payload)
          if ($wasActive) {
            Write-Log ("refreshed: " + $target.id)
          } else {
            Write-Log ("injected: " + $target.id)
          }
          # First injection can race with Codex rendering; reinstall once after it settles
          $reinstallPending = -not $wasActive
          if (Test-Path -LiteralPath $refreshPath) { Remove-Item -LiteralPath $refreshPath -Force -ErrorAction SilentlyContinue }
        }
      }
      Start-Sleep -Seconds 2
    }
  } catch {
    Write-Log ("attach failed: " + $_.Exception.Message)
    if ($cdp) { $cdp.Close() }
    Start-Sleep -Seconds 3
  }
}
