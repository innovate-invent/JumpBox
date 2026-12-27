# Runs toybox's own tests against the APE. Runs in the test container; expects
# the APE in /out and toybox at /toybox. Usage: suite.sh [BINARY], for example
# a native toybox to compare with. Test files run at the same time, each in a
# directory of its own.
cp -r /toybox /x; cd /x; cp /out/jumpbox.com /tmp/toybox; mkdir bin results; B=${1:-/tmp/toybox}
for c in $($B); do ln -sf $B bin/$c; done
export USER=$(id -un) # find's test names it, and containers don't set it
suite() {
  out=$(bash -c "export PATH=/x/bin:\$PATH; . scripts/runtest.sh; export FILES=/x/tests/files TESTDIR=/tmp/td/$1 VERBOSE=all CMDNAME=$1 C=/x/bin/$1 FAILCOUNT=0 SHOWPASS=PASS SHOWFAIL=FAIL SHOWSKIP=SKIP; mkdir -p /tmp/td/$1/$1; cd /tmp/td/$1/$1; . /x/tests/$1.test" 2>&1 </dev/null)
  echo "$1 pass=$(grep -ac ^PASS <<<"$out") fail=$(grep -ac ^FAIL <<<"$out")"
  grep -a ^FAIL <<<"$out" | sort
}
commands="cat sort sed grep cut head tail find tar cp mv xargs printf wc test date ls"
for c in $commands; do suite $c > results/$c & done
wait
for c in $commands; do cat results/$c; done
