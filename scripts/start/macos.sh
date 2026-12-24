if [ -d /Applications ] && [ "$(uname -m)" = arm64 ] && ! type ape >/dev/null 2>&1; then
o=$(command -v "$0")
t="${TMPDIR:-${HOME:-.}}/.ape-1.10"
[ -x "$t" ] || { mkdir -p "${t%/*}" && dd if="$o" skip=@MACOS_SKIP@ count=@MACOS_COUNT@ bs=1 2>/dev/null | gzip -dc >"$t.$$" && chmod 755 "$t.$$" && mv -f "$t.$$" "$t"; } || exit
exec "$t" "$o" "$@"
fi
