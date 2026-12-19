# Runs one Catch2 test executable in shards, one process per core, for the Windows CI job:
# Catch2 alone runs on one core. Usage: ci-run-test-shards.ps1 <test executable>
param([Parameter(Mandatory = $true)][string]$TestExe)

# Two timeouts doing two jobs. The inner one is per shard: a shard that has
# stopped making progress is killed, its output printed and the step fails
# naming it, because the outer timeout kills the step before the reporting
# loop runs and prints nothing at all.
#
# The outer one is for a hang, not a performance budget. At five minutes it
# was doing the second job badly: the last green run on dev finished this
# step in 4:53, so any test added anywhere failed Windows and nowhere else.
# Fifteen went the same way at 11:32. Debug MSVC runs this suite about ten
# times slower than a Debug clang build does, so this is the step that meets
# every addition first.
$exeItem = Get-Item -LiteralPath $TestExe -ErrorAction SilentlyContinue
if (-not $exeItem) {
  Write-Error "$TestExe not found"
  exit 1
}
$name = $exeItem.BaseName
# Catch2 runs one process on one core, which serialized 7000+ cases
# while the rest of the machine idled. Shards are disjoint by
# construction, and each is its own process, so suite wall time drops
# to roughly the heaviest shard. Own TMP per shard: concurrent shards
# must not collide on temp file names.
# One shard per core, at most 16: a hosted VM has few cores, and 16 shards there
# starved the tests that wait on their own worker threads past their deadlines.
$shards = [Math]::Min(16, [Environment]::ProcessorCount)
Write-Host "$([Environment]::ProcessorCount) cores"
# A shard that stopped, not one that is slow. Self-hosted, the step is
# about six minutes. Hosted dev runs take 8:30-11:00 depending on the VM,
# their heaviest shard reaching 634 s, so 12 min killed healthy shards.
$shardTimeoutMinutes = if ($env:RUNNER_ENVIRONMENT -eq 'self-hosted') { 12 } else { 20 }
# On the self-hosted runner the job is a session-0 service child, and
# Windows gives such work EcoQoS: reduced clocks, roughly half speed
# measured on the heaviest shard. The parent owns the child handles,
# so it can turn that off per process; no-op where EcoQoS never applies.
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class PowerThrottle {
    [StructLayout(LayoutKind.Sequential)]
    public struct STATE { public uint Version; public uint ControlMask; public uint StateMask; }
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool SetProcessInformation(IntPtr hProcess, int infoClass, ref STATE info, int size);
    public static bool Disable(IntPtr h) {
        var s = new STATE { Version = 1, ControlMask = 0x1, StateMask = 0 };
        return SetProcessInformation(h, 4, ref s, Marshal.SizeOf(typeof(STATE)));
    }
}
"@
$outDir = Join-Path $env:RUNNER_TEMP "test-shards\$name"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$savedTmp = $env:TMP

function Start-Shard([int]$index, [string]$tag) {
  $tmpDir = Join-Path $outDir "tmp-$tag-$index"
  New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
  $env:TMP = $tmpDir
  $env:TEMP = $tmpDir
  # Durations, so a shard killed mid-run says which case it was in:
  # Catch2 prints nothing per case otherwise, and a killed shard would
  # leave an empty file behind.
  $p = Start-Process -FilePath $exeItem.FullName `
    -ArgumentList "--abort", "--durations", "yes", "--shard-count", "$shards", "--shard-index", "$index" `
    -NoNewWindow -PassThru `
    -RedirectStandardOutput (Join-Path $outDir "$tag-$index.out") `
    -RedirectStandardError (Join-Path $outDir "$tag-$index.err")
  # Without this, ExitCode can read null after WaitForExit.
  $null = $p.Handle
  try { [PowerThrottle]::Disable($p.Handle) | Out-Null } catch {}
  $env:TMP = $savedTmp
  $env:TEMP = $savedTmp
  return @{ Index = $index; Tag = $tag; Proc = $p; Started = Get-Date; Seconds = 0; TimedOut = $false }
}

# Announce completions as they happen; a silent multi-minute wait
# reads as a hang from the run page.
function Wait-Shards($group) {
  $deadline = (Get-Date).AddMinutes($shardTimeoutMinutes)
  $pending = @($group)
  $done = 0
  while ($pending.Count -gt 0) {
    Start-Sleep -Seconds 5
    $still = @()
    foreach ($r in $pending) {
      if ($r.Proc.HasExited) {
        $done++
        $r.Seconds = [int]((Get-Date) - $r.Started).TotalSeconds
        Write-Host "$($r.Tag) $($r.Index) finished (exit $($r.Proc.ExitCode), $($r.Seconds)s, $done/$($group.Count) done)"
      } else {
        $still += $r
      }
    }
    $pending = $still

    if ($pending.Count -gt 0 -and (Get-Date) -gt $deadline) {
      foreach ($r in $pending) {
        $r.Seconds = [int]((Get-Date) - $r.Started).TotalSeconds
        $r.TimedOut = $true
        Write-Host "$($r.Tag) $($r.Index) has been running $($r.Seconds)s and is being killed"
        try { $r.Proc.Kill() } catch {}
        $null = $r.Proc.WaitForExit(30000)
      }
      $pending = @()
    }
  }
}

function Test-ShardFailed($r) {
  return $r.TimedOut -or $r.Proc.ExitCode -ne 0
}

function Write-Shard($r) {
  $out = @(Get-Content (Join-Path $outDir "$($r.Tag)-$($r.Index).out") -ErrorAction SilentlyContinue)
  $err = @(Get-Content (Join-Path $outDir "$($r.Tag)-$($r.Index).err") -ErrorAction SilentlyContinue)
  $label = "$($r.Tag) $($r.Index)/$shards"
  if ($r.TimedOut) {
    Write-Host "===== $label killed after $($r.Seconds)s ====="
    # The last case printed is the one before the hang. Output is block
    # buffered, so the last few lines of it can be lost with the kill.
    $out
  } elseif ($r.Proc.ExitCode -ne 0) {
    Write-Host "===== $label exit $($r.Proc.ExitCode) after $($r.Seconds)s ====="
    $out
  } else {
    # A green shard gets its Catch2 summary rather than 200 timings.
    Write-Host "===== $label exit 0 after $($r.Seconds)s ====="
    $out | Select-Object -Last 3
  }
  if ($err) { Write-Host "--- stderr ---"; $err }
}

$runs = @()
for ($i = 0; $i -lt $shards; $i++) {
  $runs += Start-Shard $i "shard"
}
Write-Host "launched $shards shards, killing any that has not finished in $shardTimeoutMinutes min"
Wait-Shards $runs
foreach ($r in $runs) { Write-Shard $r }
Write-Host "===== shard wall times, slowest first ====="
foreach ($r in ($runs | Sort-Object { $_.Seconds } -Descending)) {
  Write-Host ("shard {0,2}  {1,5}s" -f $r.Index, $r.Seconds)
}

# A shard that failed beside fifteen others runs again on its own, with the
# same binary: passing alone means it failed under load, not on the change.
$failed = @()
foreach ($r in @($runs | Where-Object { Test-ShardFailed $_ })) {
  Write-Host "===== retrying shard $($r.Index) alone ====="
  $retry = Start-Shard $r.Index "retry"
  Wait-Shards @($retry)
  Write-Shard $retry
  if (Test-ShardFailed $retry) {
    $failed += $r.Index
  } else {
    Write-Host "::warning title=Windows shard passed on retry::$name shard $($r.Index)/$shards failed beside the other shards and passed alone; the first run's output is above"
  }
}
if ($failed.Count -gt 0) {
  Write-Error "$name`: $($failed.Count) of $shards shards failed, also when run alone: $($failed -join ', ')"
  exit 1
}
