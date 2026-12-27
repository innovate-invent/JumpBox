#!/bin/bash
# Start the APE on Linux machines that lack what a start usually needs: tools,
# the C library, or a directory that may hold programs. Each case is its own
# container without a network, and several run at once. Needs podman or docker.
# Usage: start.sh [APE [IMAGE [SHELL]]]. APE defaults to build/out/jumpbox.com,
# IMAGE to debian:stable-slim, and SHELL, which starts it, to bash. IMAGE can
# also be Alpine, with sh.
ape=$(cd "$(dirname "${1:-build/out/jumpbox.com}")" && pwd)/$(basename "${1:-build/out/jumpbox.com}")
image=${2:-docker.io/library/debian:stable-slim}
shell=${3:-bash}
engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker)}
# Fetched first, so that no case prints the progress.
"$engine" image inspect "$image" >/dev/null 2>&1 || "$engine" pull -q "$image" >/dev/null || exit 1
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
# Containers at a time.
JOBS=${JOBS:-8}
# What the cases share. The APE is /jumpbox, read-only; a case that may change its
# file works on a copy, /opt/j/jumpbox.com, beside which nothing else lies.
cat > "$work/lib.sh" <<'LIB'
J=/opt/j/jumpbox.com
copy(){ mkdir -p /opt/j; cp /jumpbox $J; chmod 755 $J; }
# bash runs the file in a copy of itself, which remembers where programs were.
remove(){ for x; do rm -f /bin/$x /usr/bin/$x; done; hash -r; }
no_libc(){ rm -f /lib/*-linux-gnu*/libc.so.6 /usr/lib/*-linux-gnu*/libc.so.6; }
# Prints "portable" if J is still, or again, the file it was. JumpBox's own cmp
# runs through the start being tested, so a case calls this with tools in place.
same(){ cmp -s /jumpbox $J && echo portable || echo changed; }
LIB
n=0
# case NAME WANT SCRIPT [ENGINE-ARGUMENT...]
case_(){
  name=$1 want=$2 script=$3; shift 3
  n=$((n + 1)); f=$work/$(printf %03d $n)
  while [ "$(jobs -rp | wc -l)" -ge $JOBS ]; do wait -n; done
  (
    # The engine itself may fail when several containers start at once (seen
    # with podman 5 and runc: "error setting cgroup config").
    for try in 1 2 3; do
      got=$(timeout 60 "$engine" run --rm --network=none "$@" -v "$ape:/jumpbox:ro" -v "$work/lib.sh:/lib.sh:ro" \
        "$image" ${SHELL_:-$shell} -c "SH=\$(command -v ${SHELL_:-$shell}); . /lib.sh; $script" 2>&1 | tr '\n' ' ')
      case $got in "Error: "*"container"*) sleep 1;; *) break;; esac
    done
    got=${got% }
    if [ "$got" = "$want" ]; then echo "ok $name"; else echo "FAIL $name: got [$got] want [$want]"; fi > "$f"
  ) &
}
RO="--read-only --tmpfs /opt:rw,exec"
[ "$(basename "$engine")" = podman ] && RO="$RO --read-only-tmpfs=false"

case_ start-plain 'hi hi yes' '/jumpbox echo hi; /jumpbox echo hi; [ -x ~/.ape-1.10 ] && echo yes'
case_ start-through-sh hi 'cd /; sh jumpbox echo hi'
for x in gzip dd mkdir chmod mv uname; do case_ start-no-$x hi "remove $x; /jumpbox echo hi"; done
case_ start-no-chmod-cp-mode 'hi 755' 'remove chmod; /jumpbox echo hi; stat -c %a ~/.ape-1.10'
# Directories: a loader outside the user's own ones isn't left behind.
case_ start-home-noexec 'hi 0' '/jumpbox echo hi; ls -A /tmp /root /dev/shm | grep -c "[.]ape"' --tmpfs /root:rw,noexec
case_ start-shm-only 'hi 0' '/jumpbox echo hi; ls -A /dev/shm | wc -l' --read-only --tmpfs /dev/shm:rw,exec $([ "$(basename "$engine")" = podman ] && echo --read-only-tmpfs=false)
case_ start-foreign-loader 'hi' 'printf "#!/bin/sh\necho planted\n" > ~/.ape-1.10; chmod 755 ~/.ape-1.10; chown 1234 ~/.ape-1.10; /jumpbox echo hi'
case_ start-arguments 'a  b|*|' 'remove gzip; /jumpbox printf "%s|" "a  b" "*"' --tmpfs /root:rw,noexec
# The last resort. Afterwards the file is portable again, and kept its mode.
case_ start-no-tools 'works portable 755' 'copy; (PATH=/none; $J echo works); same; stat -c %a $J'
[ $shell = sh ] || SHELL_=dash case_ start-no-tools-dash 'works portable' 'copy; (PATH=/none; $J echo works); same'
case_ start-no-tools-arguments 'a  b|*| portable' 'copy; (PATH=/none; $J printf "%s|" "a  b" "*"; echo); same'
case_ start-no-tools-status '1 portable' 'copy; (PATH=/none; $J false; echo $?); same'
# Only bash reads the script itself; dash and BusyBox start /bin/sh for it,
# which needs the C library.
[ $shell = sh ] || case_ start-no-libc 'works again portable' 'copy; cp /bin/cmp /opt/cmp 2>/dev/null; no_libc; $J echo works; $J echo again; $J cmp /jumpbox $J && echo portable'
# Later starts are ordinary ones, through a kept loader.
case_ start-keeps-loader 'works yes again' 'copy; (PATH=/none; $J echo works); [ -x /opt/j/.ape-1.10 ] || [ -x ~/.ape-1.10 ] && echo yes; (PATH=/none; $J echo again)'
# A loader that couldn't be made, and without rm couldn't be deleted, mustn't
# be taken for one that runs, nor keep a working one from being saved.
case_ start-no-extract-rm 'hi kept again portable' 'copy; remove dd tail rm; $J echo hi; [ -x ~/.ape-1.10 ] && [ -s ~/.ape-1.10 ] && echo kept; $J echo again; same'
case_ start-no-mode-rm 'hi kept again portable 0' 'copy; remove chmod cp rm; $J echo hi; [ -x ~/.ape-1.10 ] && echo kept; $J echo again; same; ls -A ~ /tmp /dev/shm /opt/j | grep -c "[.]ape[.]"'
[ $shell = sh ] || case_ start-no-libc-keeps-loader 'works kept' 'copy; no_libc; $J echo works; [ -x ~/.ape-1.10 ] && [ -s ~/.ape-1.10 ] && echo kept'
# Several at once, over and over. A shell that opens the file just while another
# start has it converted takes the program for a script and fails, before the
# start script can do anything; starting again must work.
case_ start-many-at-once '40 portable' 'copy; (PATH=/none; for i in 1 2 3 4 5; do for k in 1 2 3 4 5 6 7 8; do { $J echo x || $J echo x || $J echo x; } 2>/dev/null & done; wait; done > /tmp/out); grep -c x /tmp/out; same'
cp "$ape" "$work/own.com"; chmod 755 "$work/own.com"
# The file is writable but its directory isn't: changed back in place.
case_ start-directory-readonly 'works portable' 'cd /; (PATH=/none; /mnt/jumpbox.com echo works); cmp -s /jumpbox /mnt/jumpbox.com && echo portable' $RO --tmpfs /root:ro -v "$work/own.com:/mnt/jumpbox.com"
# As above, where the system refuses programs in memory too: it runs, and says
# that the file stays converted.
cat > "$work/no-memfd.json" <<'JSON'
{"defaultAction": "SCMP_ACT_ALLOW", "syscalls": [{"names": ["memfd_create"], "action": "SCMP_ACT_ERRNO", "errnoRet": 1}]}
JSON
cp "$ape" "$work/stuck.com"; chmod 755 "$work/stuck.com"
case_ start-stays-converted 'works 1 ELF' '(PATH=/none; /mnt/jumpbox.com echo works 2>/tmp/err); grep -c "could not be changed back" /tmp/err; head -c4 /mnt/jumpbox.com | tail -c3' $RO --tmpfs /tmp:rw,noexec --tmpfs /root:ro --security-opt seccomp="$work/no-memfd.json" -v "$work/stuck.com:/mnt/jumpbox.com"
# A file left converted by a crash is put right by its next start; one
# converted on request stays converted.
case_ start-repairs 'ELF works portable' 'copy; h=$(grep -a -m1 -o "h='"'"'[^'"'"']*" $J | head -1); m=$(uname -m); [ $m = x86_64 ] || h=$(grep -a -o "h='"'"'[^'"'"']*" $J | sed -n 2p); printf "${h#???}" 1<>$J; head -c4 $J | tail -c3; echo; $J echo works; same'
case_ start-assimilated-stays 'works changed' 'copy; $J --assimilate; $J echo works; same'
# --unassimilate undoes it, in place too: with another name for the file, and
# where only the file is writable. On a portable file it changes nothing.
case_ start-unassimilate 'ELF portable works 755' 'copy; $J --assimilate; head -c4 $J | tail -c3; echo; $J --unassimilate; same; $J echo works; stat -c %a $J'
case_ start-unassimilate-portable '0 portable' 'copy; $J --unassimilate; echo $?; same'
case_ start-unassimilate-hard-link 'portable portable' 'copy; ln $J /opt/other; $J --assimilate; $J --unassimilate; same; J=/opt/other; same'
cp "$ape" "$work/undo.com"; chmod 755 "$work/undo.com"
case_ start-unassimilate-directory-readonly 'ELF portable' 'J=/mnt/jumpbox.com; $J --assimilate; head -c4 $J | tail -c3; echo; $J --unassimilate; same' $RO --tmpfs /root:rw,exec -v "$work/undo.com:/mnt/jumpbox.com"
# Neither may be written: it says so, and the file still runs.
case_ start-unassimilate-refused '1 1 ELF works' 'copy; $J --assimilate; chmod 555 $J /opt/j; $J --unassimilate 2>/tmp/err; echo $?; grep -c "change .* back: Permission denied" /tmp/err; head -c4 $J | tail -c3; echo; $J echo works' --cap-drop=DAC_OVERRIDE
# It gives the header of the machine it runs on: e_machine is 62 for x86-64 and
# 183 for aarch64. e_phentsize, near the end, is 56 unless the shell's printf
# made some earlier field longer or shorter.
for m in x86_64:62 aarch64:183; do
  case_ start-assimilate-${m%:*} "${m#*:} 56" "copy; mkdir /opt/bin; printf '#!/bin/sh\necho ${m%:*}\n' > /opt/bin/uname; chmod 755 /opt/bin/uname; PATH=/opt/bin:\$PATH \$SH \$J --assimilate; echo \$(od -An -tu1 -j18 -N1 \$J) \$(od -An -tu1 -j54 -N1 \$J)"
done
case_ start-hard-link 'works portable portable' 'copy; ln $J /opt/other; (PATH=/none; $J echo works); same; J=/opt/other; same'
# Nothing can work: say so, and leave the file alone.
case_ start-impossible '126 1' 'e=$(PATH=/none; /jumpbox echo hi 2>&1); echo $?; echo "$e" | grep -c "cannot start"'
case_ start-not-executable '126 portable' 'copy; chmod 644 $J; (PATH=/none; $SH $J echo hi 2>/dev/null; echo $?); same'
# The file itself lies where nothing may run.
case_ start-file-noexec '126 portable' 'cp /jumpbox /mnt/jumpbox.com; chmod 755 /mnt/jumpbox.com; J=/mnt/jumpbox.com; (PATH=/none; $SH $J echo hi 2>/dev/null; echo $?); same' --tmpfs /mnt:rw,noexec
wait
cat "$work"/[0-9]*
failures=$(cat "$work"/[0-9]* | grep -c '^FAIL')
echo "$failures failed"
[ "$failures" = 0 ]
