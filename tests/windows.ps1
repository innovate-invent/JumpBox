# Runs on Windows: start the APE, run commands, and report what Dropbear and
# the probe can do. Usage: windows.ps1 DIR, holding the built files.
param([string]$Out)
$Out = (Resolve-Path $Out).Path
$work = Join-Path $env:RUNNER_TEMP 'jb'
New-Item -ItemType Directory -Force $work | Out-Null
Set-Location $work
$script:failures = 0
function Check($name, $got, $want) {
  $got = "$got".Trim()
  if ($got -eq $want) { "ok $name" } else { "FAIL ${name}: got [$got] want [$want]"; $script:failures++ }
}
# A program left running after a timeout can keep its files open, so every
# run writes to files of its own, and files are read without denying writers.
$script:files = 0
function Fresh($name) { $script:files++; "$work\$script:files-$name" }
function Read-Bytes($file) {
  try {
    $s = [IO.FileStream]::new($file, 'Open', 'Read', 'ReadWrite, Delete')
    try { $m = [IO.MemoryStream]::new(); $s.CopyTo($m); , $m.ToArray() } finally { $s.Dispose() }
  } catch { $null }
}
function Read-Text($file) {
  $b = Read-Bytes $file
  if ($null -eq $b) { "[unreadable $file]" } else { [Text.Encoding]::UTF8.GetString($b) }
}
function Stop-Tree($p) {
  # Kill the programs it started too; they would otherwise hold its files.
  taskkill /T /F /PID $p.Id 2>&1 | Out-Null
  $null = $p.WaitForExit(5000)
}
function Timed($seconds, $file, $arguments) {
  # Run with a limit, returning standard output and error.
  $o = Fresh 'out.txt'; $e = Fresh 'err.txt'
  # Windows PowerShell refuses an empty argument list.
  $a = @{}; if ($arguments) { $a.ArgumentList = $arguments }
  $p = Start-Process $file @a -NoNewWindow -PassThru -RedirectStandardOutput $o -RedirectStandardError $e
  # Windows PowerShell loses the exit code unless the handle is taken first.
  $null = $p.Handle
  if (-not $p.WaitForExit($seconds * 1000)) {
    Stop-Tree $p
    $script:status = 'timed out'
    return "TIMED OUT $(Read-Text $o)$(Read-Text $e)"
  }
  $script:status = $p.ExitCode
  return "$(Read-Text $o)$(Read-Text $e)"
}
[System.Environment]::OSVersion.VersionString
(Get-MpComputerStatus -ErrorAction SilentlyContinue | Select-Object RealTimeProtectionEnabled, AntivirusSignatureVersion | Out-String).Trim()
foreach ($n in 'toybox', 'echo', 'ECHO') { Copy-Item "$Out\toybox.com" "$work\$n.exe" -Force }
Copy-Item "$Out\toybox.com" "$work\toybox.com" -Force
$T = "$work\toybox.exe"

Check 'start-exe' (Timed 30 $T 'echo hi') 'hi'
Check 'start-com' (Timed 30 "$work\toybox.com" 'echo hi') 'hi'
New-Item -ItemType Directory -Force "$work\d" | Out-Null
Copy-Item "$Out\toybox.com" "$work\d\ECHO.EXE" -Force
Check 'dispatch-upper' (Timed 30 "$work\d\ECHO.EXE" 'hi') 'hi'
# cmd passes the name as typed, so argv[0] is the relative d\ECHO.
Check 'dispatch-backslash' (Timed 30 'cmd.exe' '/c d\ECHO hi') 'hi'
[IO.File]::WriteAllText("$work\f", "b`na`nc`n")
Check 'cat' ((Timed 30 $T 'cat f') -replace "\s+", ' ') 'b a c'
Check 'sort' ((Timed 30 $T 'sort f') -replace "\s+", ' ') 'a b c'
Check 'grep' (Timed 30 $T 'grep -c a f') '1'
Check 'sed' (Timed 30 $T 'sed -n 1p f') 'b'
Check 'find' (Timed 30 $T 'find . -name f') './f'
Check 'stat' (Timed 30 $T 'stat -c %s f') '6'
Check 'sha256' ((Timed 30 $T 'sha256sum f').Split(' ')[0]) ((Get-FileHash f).Hash.ToLower())
Check 'cp' (Timed 30 $T 'cp f g') ''
Check 'tar' (Timed 30 $T 'tar cf x.tar f g') ''
Check 'tar-list' ((Timed 30 $T 'tar tf x.tar') -replace "\s+", ' ') 'f g'
Check 'absolute-path' (Timed 30 $T "cat `"$($work -replace '\\','/')/f`"").Trim().Split("`n")[0] 'b'
Check 'timezone' (Timed 30 $T 'date -u -d @0 +%Y') '1970'
$env:TZ = 'Europe/Berlin'; Check 'zone-name' (Timed 30 $T 'date -d @0 +%Z') 'CET'; Remove-Item Env:TZ
$env:PATH = "$work;$env:PATH"
[IO.File]::WriteAllText("$work\words", "a`nb`n")
Check 'xargs-self' ((Timed 30 $T 'xargs -a words -n1 toybox.exe echo got') -replace "\s+", ' ') 'got a got b'
Check 'timeout' (Timed 30 $T 'timeout 1 sleep 5') ''
Check 'uname' (Timed 30 $T 'uname -m') 'x86_64'
# Windows would drop the dot and space, so these must not be created.
New-Item -ItemType Directory -Force "$work\odd" | Out-Null
foreach ($n in 'a.', 'a ') { $null = Timed 30 $T "touch `"odd/$n`""; Check "refuse-[$n]" $script:status 1 }
Check 'refuse-left-nothing' (Get-ChildItem "$work\odd").Count 0
"--- probe"
Copy-Item "$Out\probe.com" "$work\probe.exe" -Force
Timed 60 "$work\probe.exe" ''
"--- Dropbear"
Copy-Item "$Out\dropbear.com" "$work\dropbear.exe" -Force
Copy-Item "$Out\dropbearkey.com" "$work\dropbearkey.exe" -Force
Timed 60 "$work\dropbearkey.exe" '-t ed25519 -f hk'
New-Item -ItemType Directory -Force "$work\home\.ssh" | Out-Null
cmd /c "ssh-keygen -q -t ed25519 -N `"`" -f `"$work\ck`""
Copy-Item "$work\ck.pub" "$work\home\.ssh\authorized_keys" -Force
icacls "$work\ck" /inheritance:r /grant "$($env:USERNAME):F" | Out-Null
$unixWork = '/' + ($work.Substring(0,1)) + ($work.Substring(2) -replace '\\','/')
$env:HOME = "$unixWork/home"; $env:USER = $env:USERNAME
function Ssh($command, $stdin) {
  $line = "/c ssh.exe -p 2222 -i ck -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=kh $($env:USERNAME)@127.0.0.1 $command"
  if ($stdin) { $line += " < `"$stdin`"" }
  $r = (Timed 60 'cmd.exe' $line) -replace 'Warning: Permanently[^\n]*\n', ''
  "  [$command] -> [$($r.Trim())] status $script:status"
}
function Direct($label, $line) {
  $r = Timed 60 'cmd.exe' "/c $line"
  "  [$label] -> [$($r.Trim())] status $script:status"
}
"expected: $((Get-FileHash "$Out\toybox.com").Hash.ToLower()) bytes $((Get-Item "$Out\toybox.com").Length)"
Copy-Item "$Out\minishell.com" "$work\minishell.exe" -Force
function Serve($shell, [scriptblock]$commands) {
  $env:SHELL = $shell
  "-- session shell: $shell"
  # -e passes on the environment: PowerShell needs SystemRoot.
  $o = Fresh 'db.out'; $e = Fresh 'db.err'
  $d = Start-Process "$work\dropbear.exe" -ArgumentList "-F -E -e -p 127.0.0.1:2222 -r hk -D $unixWork/home/.ssh" -NoNewWindow -PassThru -RedirectStandardOutput $o -RedirectStandardError $e
  Start-Sleep 5
  & $commands
  Stop-Tree $d
  "$(Read-Text $o)$(Read-Text $e)" -split "`r?`n" | Select-String -NotMatch 'must be owned' | Select-Object -Last 4
  Start-Sleep 1
}
$big = "$Out\toybox.com"
"-- without SSH"
Direct 'cosmo program' "toybox.exe sha256sum < `"$big`""
Direct 'PowerShell running it' "powershell -c `"toybox.exe sha256sum`" < `"$big`""
Direct 'minishell running it' "minishell.exe -c `"run toybox.exe sha256sum`" < `"$big`""
Direct 'cosmo exit 7' 'minishell.exe -c "exit 7"'
Direct 'native exit 7' 'exit 7'
function Compare-Bytes($label, $file) {
  $a = [IO.File]::ReadAllBytes($big); $b = Read-Bytes $file
  if ($null -eq $b) { "  [$label] output missing or unreadable"; return }
  $n = [Math]::Min($a.Length, $b.Length); $k = 0
  while ($k -lt $n -and $a[$k] -eq $b[$k]) { $k++ }
  $same = ($k -eq $a.Length -and $a.Length -eq $b.Length)
  "  [$label] sent $($a.Length) got $($b.Length) same $same first difference at $k"
}
"-- pipe to a native program, without SSH"
Copy-Item "$Out\pipeprobe.com" "$work\pipeprobe.exe" -Force
$cat = '/C/Program Files/Git/usr/bin/cat.exe'
# Repeated, because the faults are races.
foreach ($kind in 'pipe', 'socketpair') { foreach ($mode in 'block', 'nonblock', 'nonblock', 'nonblock', 'nonblock', 'nonblock') {
  $g = Fresh 'got.bin'
  Timed 60 "$work\pipeprobe.exe" "$kind $mode `"$big`" `"$g`" `"$cat`""
  Compare-Bytes "$kind $mode" $g
} }
"-- pipe to a Cosmopolitan program, without SSH"
foreach ($kind in 'pipe', 'socketpair') { foreach ($mode in 'block', 'nonblock') {
  $g = Fresh 'got.bin'
  Timed 60 "$work\pipeprobe.exe" "$kind $mode `"$big`" `"$g`" `"$work\toybox.exe`" cat"
  Compare-Bytes "cosmo child, $kind $mode" $g
  $g = Fresh 'got.bin'
  Timed 120 "$work\pipeprobe.exe" "$kind $mode `"$big`" `"$g`" `"$work\minishell.exe`" -c slowcopy"
  Compare-Bytes "slow cosmo child, $kind $mode" $g
} }
Serve "$unixWork/minishell.exe" {
  Ssh 'exit 7'
  Ssh 'count' $big
  Ssh "run $unixWork/toybox.exe sha256sum" $big
  Ssh 'run /C/Windows/System32/cmd.exe /c exit 7'
}
Serve '/C/Program Files/Git/bin/bash.exe' {
  Ssh 'exit 7'
  $g = Fresh 'ssh.bin'
  Ssh "`"cat > $($g -replace '\\','/')`"" $big
  Compare-Bytes 'bash cat over SSH' $g
  Ssh "`"$($work -replace '\\','/')/toybox.exe sha256sum`"" $big
}
Serve '/C/Windows/System32/WindowsPowerShell/v1.0/powershell.exe' {
  Ssh 'exit 7'
  Ssh "$work\toybox.exe sha256sum" $big
}
"$script:failures failed"
exit [int]($script:failures -gt 0)
