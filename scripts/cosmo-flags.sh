# Sourced by the build scripts. Sets CFLAGS for building toybox with cosmocc.
#
# Cosmopolitan's OS constants are extern variables behind self-named macros.
# toybox's portability.h defines any that aren't macros yet to Linux numbers, so
# the headers must be included first. The -D flags cover constants Cosmopolitan
# (4.0.2, libc/sysv/consts/{o,seek}.h) declares without the macro.
# _GNU_SOURCE exposes memmem() and strcasestr().
# The development branch (adc7a323) has O_DIRECT as a macro and no O_PATH; opening
# for reading is toybox's own substitute where there is none.
if grep -q '_O_PATH' /opt/cosmocc/include/libc/sysv/consts/o.h; then
  O_FLAGS="-DO_PATH=0"
else
  O_FLAGS="-DO_PATH=O_PATH -DO_DIRECT=O_DIRECT"
fi
export CFLAGS="-D_GNU_SOURCE \
-include fcntl.h -include unistd.h -include sys/resource.h \
-include sys/statfs.h -include sched.h -include libc/sysv/consts/seek.h \
$O_FLAGS -DSEEK_DATA=SEEK_DATA -DSEEK_HOLE=SEEK_HOLE"

# Cosmopolitan (4.0.2, third_party/tz/localtime.c) links only a subset of the
# timezone files its library contains, and doesn't look names up in the host's
# database. Each file is a symbol named after its path; request all of them.
ZONES="$(x86_64-linux-cosmo-nm -g --defined-only \
  /opt/cosmocc/x86_64-linux-cosmo/lib/libcosmo.a 2>/dev/null |
  grep -o 'usr/share/zoneinfo/[^ ]*' | sort -u)"
[ -n "$ZONES" ] || { echo "no timezone symbols in libcosmo.a" >&2; exit 1; }
export LDFLAGS="$(printf -- '-Wl,-u,%s ' $ZONES)"
