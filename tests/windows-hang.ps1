# Runs on Windows: repeat one transfer that has hung, and describe each hang.
# Usage: windows-hang.ps1 DIR DUMPS [SECONDS], where DIR holds the built files,
# DUMPS receives memory dumps and SECONDS limits the whole run.
param([string]$Out, [string]$Dumps, [int]$Seconds = 1200)
$Out = (Resolve-Path $Out).Path
New-Item -ItemType Directory -Force $Dumps | Out-Null
$Dumps = (Resolve-Path $Dumps).Path
$work = Join-Path $env:RUNNER_TEMP 'jb'
New-Item -ItemType Directory -Force $work | Out-Null
Set-Location $work
# Dumps hold the environment and are published, so keep the runner's out of it.
Get-ChildItem Env: | Where-Object Name -Match '^(GITHUB|ACTIONS|RUNNER)_|TOKEN|SECRET' | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$limit = 20000        # ms, for one transfer, which normally takes under 1 s
$maximumDumped = 4    # hangs described per run
Add-Type @'
using System; using System.IO; using System.Runtime.InteropServices;
public static class Dump {
  [DllImport("dbghelp.dll", SetLastError = true)]
  static extern bool MiniDumpWriteDump(IntPtr p, int pid, IntPtr file, int type, IntPtr a, IntPtr b, IntPtr c);
  public static bool Write(System.Diagnostics.Process p, string path) {
    using (var f = new FileStream(path, FileMode.Create))
      // with full memory, handle data and thread info
      return MiniDumpWriteDump(p.Handle, p.Id, f.SafeFileHandle.DangerousGetHandle(), 0x1006, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
  }
}
'@
$cdb = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe'
"cdb: $(Test-Path $cdb)  processors: $env:NUMBER_OF_PROCESSORS  $([System.Environment]::OSVersion.VersionString)"
$cat = '/C/Program Files/Git/usr/bin/cat.exe'
$big = "$Out\toybox.com"
$size = (Get-Item $big).Length
function Describe($name) {
  $script:dumped++
  Get-CimInstance Win32_Process | Where-Object Name -Match '^(pipeprobe|cat)' | ForEach-Object {
    $p = Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue
    "  pid $($_.ProcessId) parent $($_.ParentProcessId) cpu $($p.CPU) $($_.CommandLine)"
    foreach ($t in $p.Threads) { "    thread $($t.Id) $($t.ThreadState) $($t.WaitReason) start $('{0:x}' -f [long]$t.StartAddress)" }
    if ($p) { "    dump $([Dump]::Write($p, "$Dumps\$name-$($p.Id)-$($p.ProcessName).dmp"))" }
    if ($p -and (Test-Path $cdb)) { & $cdb -pv -p $p.Id -c '~*kb 30; !handle 0 0; qd' 2>&1 | Select-Object -Last 140 | ForEach-Object { "    $_" } }
  }
}
$dumped = 0; $runs = @{}; $hangs = @{}; $wrong = @{}; $slowest = 0.0
$clock = [Diagnostics.Stopwatch]::StartNew()
for ($i = 0; $clock.Elapsed.TotalSeconds -lt $Seconds; $i++) {
  # A fresh copy starts cold, as in the run that hung.
  $kind = @('warm', 'fresh')[$i % 2]
  if ($kind -eq 'fresh' -or $i -eq 0) { $exe = "$work\pipeprobe$i.exe"; Copy-Item "$Out\pipeprobe.com" $exe -Force }
  $one = [Diagnostics.Stopwatch]::StartNew()
  $got = "$work\got$i.bin"
  $null = $p = Start-Process $exe -ArgumentList "pipe block `"$big`" got$i.bin `"$cat`"" -NoNewWindow -PassThru -RedirectStandardOutput "$work\o.txt" -RedirectStandardError "$work\e.txt"
  $runs[$kind]++
  if (-not $p.WaitForExit($limit)) {
    $hangs[$kind]++
    "HANG $i $kind after $([int]$clock.Elapsed.TotalSeconds) s; received $((Get-Item $got -ErrorAction SilentlyContinue).Length) of $size"
    if ($dumped -lt $maximumDumped) { Describe "hang$i" }
    Get-Process | Where-Object { $_.ProcessName -match '^(pipeprobe|cat)' } | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep 1
  } else {
    $slowest = [Math]::Max($slowest, $one.Elapsed.TotalSeconds)
    if ((Get-Item $got -ErrorAction SilentlyContinue).Length -ne $size) { $wrong[$kind]++; "WRONG $i $kind $(Get-Content "$work\e.txt" -Raw)" }
  }
  Remove-Item $got -ErrorAction SilentlyContinue
  if ($i -gt 0 -and $kind -eq 'fresh') { Get-ChildItem "$work\pipeprobe*.exe" | Where-Object FullName -ne $exe | Remove-Item -ErrorAction SilentlyContinue }
}
foreach ($k in 'warm', 'fresh') { "TOTAL ${k}: runs $([int]$runs[$k]) hangs $([int]$hangs[$k]) wrong $([int]$wrong[$k])" }
"slowest finished: $([Math]::Round($slowest, 2)) s"
exit 0
