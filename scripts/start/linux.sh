# Start on Linux and the BSDs, ahead of Cosmopolitan's own start script, which
# needs mkdir, dd, gzip, chmod and mv and tries one directory. embed.py drops
# the comment lines here, and fills in the @NAMES@. Runs in any POSIX shell
# that has [ -O ] and [ -k ], as bash, dash and BusyBox do. No command here may
# read "printf" and a single quote: the loader looks for those in this script.
if [ ! -d /Applications ] && [ x"$1" != x--assimilate ] && ! type ape >/dev/null 2>&1; then
o=$(command -v "$0")
# Started as "sh jumpbox.com", which need not be in PATH.
[ "$o" ] || o=$0
case $o in */*) ;; *) o=./$o;; esac
c="${TMPDIR:-${HOME:-.}}/.ape-1.10"
# Try the loader with -h, which prints its usage, as BusyBox's [ -x ] doesn't
# see that a mount is noexec.
jb_runs() { "$t" -h >/dev/null 2>&1; }
# Find a loader kept by an earlier start, if this user's own: another user
# could plant one where the directory is shared. An empty file would run, as a
# script that does nothing.
jb_kept() {
for t in "$c" "${o%/*}/.ape-1.10"; do
[ -O "$t" ] && [ -f "$t" ] && [ -s "$t" ] && jb_runs && return
done
return 1
}
jb_kept && exec "$t" "$o" "$@"
m=$(uname -m 2>/dev/null)
if [ ! "$m" ] && [ -r /proc/cpuinfo ]; then
while read -r l; do
case $l in
vendor_id*) m=x86_64; break;;
"CPU implementer"*) m=aarch64; break;;
esac
done </proc/cpuinfo
fi
# Where the loader lies in this file, and the ELF header for this machine.
case $m in
x86_64|amd64) s=@X86_64_SKIP@ n=@X86_64_COUNT@ h='@X86_64_HEADER@';;
aarch64|arm64) s=@AARCH64_SKIP@ n=@AARCH64_COUNT@ h='@AARCH64_HEADER@';;
*) s=;;
esac
if [ "$s" ]; then
u=$(umask)
umask 077
# > creates files only, and >| overwrites.
set -C
jb_extract() { { dd if="$o" skip=$s count=$n bs=1 || tail -c +$((s+1)) "$o" | head -c $n; } >|"$t" 2>/dev/null; }
jb_have() { type "$1" >/dev/null 2>&1; }
# Make $t the loader, unless it exists. Without chmod, a copied program lends
# its mode. Without the tools for either step no file is made, as there may be
# no rm to delete it with.
jb_loader() {
jb_have chmod || jb_have cp || return 1
jb_have dd || { jb_have tail && jb_have head; } || return 1
{ true >"$t"; } 2>/dev/null || return 1
jb_extract
chmod 700 "$t" 2>/dev/null || { cp -p /bin/sh "$t" 2>/dev/null && jb_extract; }
[ -s "$t" ] && jb_runs && return
rm -f "$t" 2>/dev/null
return 1
}
t=$c
[ -d "${c%/*}" ] || mkdir -p "${c%/*}" 2>/dev/null
jb_loader && umask $u && exec "$t" "$o" "$@"
# Elsewhere the loader isn't kept: it is deleted once open, where that works.
for d in "$TMPDIR" "$HOME" "$XDG_RUNTIME_DIR" /dev/shm /tmp /var/tmp /run "${o%/*}" .; do
[ -d "$d" ] && [ -w "$d" ] || continue
# In others' directories without the sticky bit, they could swap the file.
# Whoever can write beside the program can swap that anyway.
[ -O "$d" ] || [ -k "$d" ] || [ "$d" = "${o%/*}" ] || continue
t=$d/.ape.$$
jb_loader || continue
umask $u
exec 9<"$t"
[ -e /proc/self/fd/9 ] && rm -f "$t" 2>/dev/null && exec /proc/self/fd/9 "$o" "$@"
exec "$t" "$o" "$@"
done
umask $u
# The last resort: make this file a program for this machine. It changes
# itself back as it starts (start/restore.c), told by a mark in the header.
jb_convert() {
read -r l <"$o"
case $l in ?ELF*) return;; esac
{ printf "$h" 1<>"$o"; } 2>/dev/null
read -r l <"$o"
case $l in ?ELF*) return;; esac
return 1
}
if [ -w "$o" ] && [ -x "$o" ] && [ -e /proc/self/exe ]; then
# First a trial, which also changes the file back and keeps the loader if it
# can. Starting fails while another start writes the header, so try again: many
# times, as on a busy machine that start may have to wait for its turn. It may
# also have kept the loader by now.
i=0
while [ $i -lt 1000 ]; do
i=$((i+1))
jb_kept && exec "$t" "$o" "$@"
jb_convert && ( exec "$o" true ) 2>/dev/null || continue
jb_kept && exec "$t" "$o" "$@"
jb_convert
# Only bash has this, and goes on to try again. Other shells exit if exec
# fails, and the next start changes the file back.
shopt -s execfail 2>/dev/null
exec "$o" "$@"
done
{ printf "@HEADER@" 1<>"$o"; } 2>/dev/null
fi
echo "$0: cannot start: no directory here allows running programs, and this file cannot be changed to run directly. Copy it to a place where it is writable and may run." >&2
exit 126
fi
fi
