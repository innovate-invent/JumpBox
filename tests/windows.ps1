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
foreach ($n in 'jumpbox', 'echo', 'ECHO') { Copy-Item "$Out\jumpbox.com" "$work\$n.exe" -Force }
Copy-Item "$Out\jumpbox.com" "$work\jumpbox.com" -Force
$T = "$work\jumpbox.exe"

Check 'start-exe' (Timed 30 $T 'echo hi') 'hi'
Check 'start-com' (Timed 30 "$work\jumpbox.com" 'echo hi') 'hi'
New-Item -ItemType Directory -Force "$work\d" | Out-Null
Copy-Item "$Out\jumpbox.com" "$work\d\ECHO.EXE" -Force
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
# Commands that read system information. PowerShell's -eq ignores case.
Check 'gzip' (Timed 30 $T 'gzip -k f') ''
Check 'gunzip' (Timed 30 $T 'gzip -dc f.gz').Trim().Split("`n")[0] 'b'
Check 'hostname' (Timed 30 $T 'hostname') $env:COMPUTERNAME
Check 'uptime' ((Timed 30 $T 'uptime') -match ' up .*load average') $true
Check 'free' ((Timed 30 $T 'free') -match '(?m)^Mem:') $true
Check 'getconf' (Timed 30 $T 'getconf PAGESIZE') '4096'
Check 'w' ((Timed 30 $T 'w').Substring(0, 4)) 'USER'
# The mount table, which Cosmopolitan builds with one line per drive.
Check 'df' ((Timed 30 $T 'df') -match '(?m)^C:\s.*\s/c$') $true
Check 'mount' ((Timed 30 $T 'mount') -match '(?m)^C: on /c type ') $true
Check 'mount-refused' (Timed 30 $T 'mount -t ntfs C: /x') "mount: only for Linux: use this system's own command"
Check 'umount-refused' (Timed 30 $T 'umount /x') "umount: only for Linux: use this system's own command"
# Network adapters and addresses, which JumpBox's netlink answers give.
$loopback = Get-NetIPAddress -IPAddress 127.0.0.1
$ip = Timed 30 $T 'ip addr'
$wanted = @(Get-NetIPAddress | Where-Object { $_.AddressState -eq 'Preferred' } | ForEach-Object { ($_.IPAddress -replace '%.*') + '/' + $_.PrefixLength })
Check 'ip-addresses' (@($wanted | Where-Object { $ip -notmatch "(?m)^    inet6? $([regex]::Escape($_)) " }).Count) 0
Check 'ip-loopback' ($ip -match "(?m)^$($loopback.InterfaceIndex): \S+: <\S*LOOPBACK\S*> ") $true
Check 'ip-full-name' ($ip -match "(?m)^    alias $([regex]::Escape($loopback.InterfaceAlias))\r?$") $true
# Windows lists only adapters that carry IP, which leaves out the hardware half
# of a virtual machine's accelerated adapter.
$adapter = Get-NetAdapter | Where-Object { $_.Status -eq 'Up' -and (Get-NetIPAddress -InterfaceIndex $_.ifIndex -ErrorAction SilentlyContinue) } | Select-Object -First 1
Check 'ip-hardware' ($ip -match "(?m)^$($adapter.ifIndex): .*[\r\n]+    link/ether $($adapter.MacAddress.ToLower() -replace '-', ':')") $true
if ($ip -notmatch "(?m)^$($adapter.ifIndex): ") {
  "--- jumpbox ip addr"; $ip -replace '(?m)^    inet.*$', '    (address)'
  "--- adapters"; Get-NetAdapter -IncludeHidden | Format-Table ifIndex, Name, InterfaceDescription, Status | Out-String
}
Check 'ip-refused' (Timed 30 $T 'ip link set Ethernet down') "ip: only for Linux: use this system's own command"
# Every route that Windows lists, and no others.
$routes = @((Timed 30 $T 'ip route show table all') -split "\r?\n" | Where-Object { $_ })
$wanted = @(Get-NetRoute)
Check 'ip-route-count' $routes.Count $wanted.Count
Check 'ip-routes' (@($wanted | Where-Object {
  $destination = $_.DestinationPrefix -replace '^(0\.0\.0\.0|::)/0$', 'default' -replace '^([\d.]+)/32$', '$1' -replace '^(.*:.*)/128$', '$1'
  $line = "(^| )$([regex]::Escape($destination)) "
  if ($_.NextHop -notin '0.0.0.0', '::') { $line += "via $([regex]::Escape(($_.NextHop -replace '%.*'))) " }
  $line += ".*metric $($_.RouteMetric + $_.InterfaceMetric)\b"
  -not ($routes -match $line)
} | ForEach-Object { $_.DestinationPrefix }) -join ' ') ''
Check 'ip-route-get-refused' (Timed 30 $T 'ip route get 1.1.1.1') 'ip: RTNETLINK answers: Not supported'
# The current user's own group, as Windows has no group database here.
Check 'id-group' ((Timed 30 $T 'id -gn').Trim()) $env:USERNAME
Check 'id' ((Timed 30 $T 'id') -match '^uid=(\d+)\((.+)\) gid=\1\(\2\) groups=\1\(\2\)\s*$') $true
# Processes, from JumpBox's process backend: a copy named sleep.exe runs
# toybox's sleep.
Copy-Item $T "$work\sleep.exe" -Force
$sleep = Start-Process "$work\sleep.exe" -ArgumentList '60' -NoNewWindow -PassThru
Start-Sleep 2
Check 'ps-system' ((Timed 30 $T 'ps -A -o pid=,comm=') -match '(?m)^\s*4\s+System\s*$') $true
Check 'ps-pid' ((Timed 30 $T "ps -o pid= -p $($sleep.Id)").Trim()) "$($sleep.Id)"
Check 'pidof' (Timed 30 $T 'pidof sleep') "$($sleep.Id)"
Check 'pgrep' (Timed 30 $T 'pgrep -l sleep') "$($sleep.Id) sleep.exe"
Check 'pgrep-user' (Timed 30 $T "pgrep -u $($env:USERNAME.ToUpper()) sleep") "$($sleep.Id)"
# An account other than the current user's, in any case.
Check 'ps-account' (((Timed 30 $T 'ps -u system -o user=') -split '\s+' | Where-Object { $_ } | Sort-Object -Unique) -join ' ') 'SYSTEM'
Check 'ps-no-account' ((Timed 30 $T 'ps -u no-such-account') -match 'bad -u') $true
Check 'ps-user' ((Timed 30 $T "ps -o user= -p $($sleep.Id)").Trim()) $env:USERNAME
$null = Timed 30 $T 'killall sleep'
Check 'killall' $sleep.WaitForExit(10000) 'True'
$env:PATH = "$work;$env:PATH"
[IO.File]::WriteAllText("$work\words", "a`nb`n")
Check 'xargs-self' ((Timed 30 $T 'xargs -a words -n1 jumpbox.exe echo got') -replace "\s+", ' ') 'got a got b'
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
"expected: $((Get-FileHash "$Out\jumpbox.com").Hash.ToLower()) bytes $((Get-Item "$Out\jumpbox.com").Length)"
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
$big = "$Out\jumpbox.com"
"-- without SSH"
Direct 'cosmo program' "jumpbox.exe sha256sum < `"$big`""
Direct 'PowerShell running it' "powershell -c `"jumpbox.exe sha256sum`" < `"$big`""
Direct 'minishell running it' "minishell.exe -c `"run jumpbox.exe sha256sum`" < `"$big`""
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
  Timed 60 "$work\pipeprobe.exe" "$kind $mode `"$big`" `"$g`" `"$work\jumpbox.exe`" cat"
  Compare-Bytes "cosmo child, $kind $mode" $g
  $g = Fresh 'got.bin'
  Timed 120 "$work\pipeprobe.exe" "$kind $mode `"$big`" `"$g`" `"$work\minishell.exe`" -c slowcopy"
  Compare-Bytes "slow cosmo child, $kind $mode" $g
} }
Serve "$unixWork/minishell.exe" {
  Ssh 'exit 7'
  Ssh 'count' $big
  Ssh "run $unixWork/jumpbox.exe sha256sum" $big
  Ssh 'run /C/Windows/System32/cmd.exe /c exit 7'
}
Serve '/C/Program Files/Git/bin/bash.exe' {
  Ssh 'exit 7'
  $g = Fresh 'ssh.bin'
  Ssh "`"cat > $($g -replace '\\','/')`"" $big
  Compare-Bytes 'bash cat over SSH' $g
  Ssh "`"$($work -replace '\\','/')/jumpbox.exe sha256sum`"" $big
}
Serve '/C/Windows/System32/WindowsPowerShell/v1.0/powershell.exe' {
  Ssh 'exit 7'
  Ssh "$work\jumpbox.exe sha256sum" $big
}
"--- agent"
# The agent listens for one session, served by the embedded Dropbear, and
# the client is Windows' own ssh.exe.
New-Item -ItemType Directory -Force "$work\akeys" | Out-Null
Copy-Item "$work\ck.pub" "$work\akeys\authorized_keys" -Force
$script:port = 2400
$client = "-i ck -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=NUL -o LogLevel=ERROR"
# Start an agent with these options, run the client line through cmd, and
# note whether the agent exited by itself afterwards.
function Agent($options, $line) {
  $script:port++
  $e = Fresh 'agent.err'
  # Serial lines and file pairs are channels of their own, not TCP.
  $listen = if ($options -match '(^| )-[rt] ') { '' } else { "-l 127.0.0.1:$($script:port)" }
  $a = Start-Process $T -ArgumentList "agent -k $unixWork/akeys $listen $options" -NoNewWindow -PassThru -RedirectStandardError $e
  $null = $a.Handle
  Start-Sleep 2
  $r = Timed 60 'cmd.exe' "/c $($line -replace 'PORT', $script:port)"
  $script:agentExited = $a.WaitForExit(10000)
  if (-not $script:agentExited) { Stop-Tree $a; "  agent log: $(Read-Text $e)" | Out-Host }
  $r
}
function Agent-Ssh($options, $user, $command, $stdin) {
  $line = "ssh.exe -p PORT $client $user@127.0.0.1 $command"
  if ($stdin) { $line += " < `"$stdin`"" }
  Agent $options $line
}
$sum = "$((Get-FileHash $big -Algorithm SHA256).Hash.ToLower())  -"
$me = $env:USERNAME
# The default shell, PowerShell.
Check 'agent-command' (Agent-Ssh '' $me 'echo hi') 'hi'
Check 'agent-exits' $script:agentExited 'True'
$null = Agent-Ssh '' $me 'exit 7'
Check 'agent-exit-status' $script:status 7
# One quoted argument, so ssh.exe sends the command as it is.
Check 'agent-quotes' (Agent-Ssh '' $me '"echo \"a  b\""') 'a  b'
Check 'agent-input' (Agent-Ssh '' $me "$work\jumpbox.exe sha256sum" $big) $sum
Check 'agent-any-login-name' (Agent-Ssh '' 'nosuchuser' 'echo hi') 'hi'
Check 'agent-run-by-name' (Agent-Ssh '' $me 'jumpbox.exe echo hi') 'hi'
# The fallback shell where PowerShell is missing: the binary itself, whose
# -c runs the line with %ComSpec% unchanged.
$fallback = "-s $unixWork/jumpbox.exe"
Check 'fallback-quotes' (Agent-Ssh $fallback $me '"echo \"a  b\""') '"a  b"'
$null = Agent-Ssh $fallback $me 'exit 9'
Check 'fallback-exit-status' $script:status 9
Check 'fallback-drive-path' (Agent-Ssh $fallback $me "$work\jumpbox.exe echo hi") 'hi'
Check 'fallback-input' (Agent-Ssh $fallback $me "$work\jumpbox.exe sha256sum" $big) $sum
Check 'fallback-exits' $script:agentExited 'True'
# With no command, the fallback starts as a login shell and runs cmd.exe,
# here reading a script; cmd.exe echoes each command after its prompt.
$loginScript = Fresh 'login.cmd'
Set-Content -Path $loginScript -Value "echo login-ok`r`nexit 4`r`n" -NoNewline
$out = Agent-Ssh $fallback $me '' $loginScript
Check 'fallback-login' (($out -split "`r?`n") -contains 'login-ok') 'True'
Check 'fallback-login-exit-status' $script:status 4
# Terminal sessions (ssh -tt): the agent's pty command runs the shell in a
# pseudoconsole, whose output carries the console's escape sequences.
$esc = [char]27; $bel = [char]7
function Plain-Lines($text) {
  ("$text" -replace "$esc\[[0-9;?]*[A-Za-z]|$esc\][^$bel]*$bel", '') -split "`r?`n" | ForEach-Object { $_.Trim() }
}
function Term-Ssh($options, $command) {
  Agent $options "ssh.exe -tt -p PORT $client $me@127.0.0.1 $command < NUL"
}
$out = Term-Ssh '' '"[Console]::IsOutputRedirected; exit 7"'
Check 'term-console' ((Plain-Lines $out) -contains 'False') 'True'
Check 'term-exit-status' $script:status 7
$out = Term-Ssh $fallback '"echo term-fallback & exit 6"'
Check 'term-fallback' ((Plain-Lines $out) -contains 'term-fallback') 'True'
Check 'term-fallback-exit-status' $script:status 6
# With no command, pty gives the fallback a login shell's name (-a), and it
# runs cmd.exe, here reading a script typed ahead into the terminal.
$termScript = Fresh 'term.txt'
Set-Content -Path $termScript -Value "echo term-login-ok`r`nexit 3`r`n" -NoNewline
$out = Agent $fallback "ssh.exe -tt -p PORT $client $me@127.0.0.1 < `"$termScript`""
# The pseudoconsole may place lines with cursor moves rather than line ends,
# so look for the output anywhere but in the echoed command.
$plain = (Plain-Lines $out) -join "`n"
Check 'term-fallback-login' ($plain -match '(?<!echo )term-login-ok') 'True'
if ($plain -notmatch '(?<!echo )term-login-ok') { "term-fallback-login output: [$plain]" }
Check 'term-fallback-login-exit-status' $script:status 3
Check 'term-exits' $script:agentExited 'True'
# scp -O runs the agent's own scp, which takes Cosmopolitan's paths.
function Unix-Path($path) { '/' + $path.Substring(0,1) + ($path.Substring(2) -replace '\\','/') }
$scp = "scp.exe -O -q -P PORT $client"
$up = Fresh 'up.bin'; $down = Fresh 'down.bin'
$null = Agent '' "$scp `"$big`" $($me)@127.0.0.1:$(Unix-Path $up)"
Check 'scp-upload' ((Get-FileHash $up -ErrorAction SilentlyContinue).Hash -eq (Get-FileHash $big).Hash) 'True'
$null = Agent '' "$scp $($me)@127.0.0.1:$(Unix-Path $up) `"$down`""
Check 'scp-download' ((Get-FileHash $down -ErrorAction SilentlyContinue).Hash -eq (Get-FileHash $big).Hash) 'True'
# A file pair, through the link layer, with relay as ssh.exe's ProxyCommand.
# Windows' ssh.exe kills relay with TerminateProcess() as it exits, before
# relay passes on the goodbye, so the agent must end with the session's
# channel (-X): its keepalive and the link's timeout are off here.
function Files-Ssh($command, $stdin) {
  $m2a = Fresh 'm2a'; $a2m = Fresh 'a2m'
  $line = "ssh.exe $client -o `"ProxyCommand=$work\jumpbox.exe relay -r $a2m -w $m2a`" $me@files $command"
  if ($stdin) { $line += " < `"$stdin`"" }
  Agent "-r $(Unix-Path $m2a) -w $(Unix-Path $a2m) -K 0 -o timeout=0" $line
}
Check 'files-command' (Files-Ssh 'echo hi') 'hi'
Check 'files-exits' $script:agentExited 'True'
Check 'files-input' (Files-Ssh "$work\jumpbox.exe sha256sum" $big) $sum
# With only one channel, failing to connect ends the agent, and it says why.
$out = Timed 30 $T "agent -k $unixWork/akeys -c 127.0.0.1:1"
Check 'connect-refused' ($out -match 'Connection refused') 'True'
# Several channels: one that fails, a listening port, and with -a a file pair
# beside the program.
Check 'several-listen' (Agent-Ssh '-c 127.0.0.1:1' $me 'echo hi') 'hi'
$to = "$work\jumpbox.to-agent"; $from = "$work\jumpbox.from-agent"
foreach ($f in $to, $from) { [IO.File]::WriteAllBytes($f, [byte[]]::new(65 * 4096)) }
Check 'find-files' (Agent '-a' "ssh.exe $client -o `"ProxyCommand=$work\jumpbox.exe relay -r $from -w $to`" $me@files echo hi") 'hi'
Check 'find-files-exits' $script:agentExited 'True'
Remove-Item $to, $from -ErrorAction SilentlyContinue
"--- run"
Check 'run-c-drive-path' (Timed 30 $T "run -c `"$work\jumpbox.exe echo hi`"") 'hi'
$null = Timed 30 $T 'run -c "exit 5"'
Check 'run-c-exit-status' $script:status 5
Check 'run-program' (Timed 30 $T 'run cmd.exe /c echo direct') 'direct'
# Starting the APE with standard input redirected from a file leaves the
# file's shared position where it was, for the next reader (fstat() reads
# its first bytes to tell an executable).
$redir = Fresh 'redir.txt'
Set-Content -Path $redir -Value "first-line`r`nsecond`r`n" -NoNewline
Check 'redirected-input-position' (cmd.exe /c "(`"$T`" true & findstr first) < `"$redir`"") 'first-line'
"$script:failures failed"
exit [int]($script:failures -gt 0)
