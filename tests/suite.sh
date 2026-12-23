# Runs in the test container; expects the APE in /out and toybox at /toybox.
cp -r /toybox /x; cd /x; cp /out/jumpbox.com /tmp/toybox; mkdir bin; B=${1:-/tmp/toybox}
for c in $($B); do ln -sf $B bin/$c; done
for c in cat sort sed grep cut head tail find tar cp mv xargs printf wc test date ls; do
 for f in tests/$c.test; do out=$(bash -c "export PATH=/x/bin:\$PATH; . scripts/runtest.sh; export FILES=/x/tests/files TESTDIR=/tmp/td VERBOSE=all CMDNAME=$c C=/x/bin/$c FAILCOUNT=0 SHOWPASS=PASS SHOWFAIL=FAIL SHOWSKIP=SKIP; mkdir -p /tmp/td/$c; cd /tmp/td/$c; . /x/tests/$c.test" 2>&1 </dev/null); echo "$c pass=$(grep -ac ^PASS <<<"$out") fail=$(grep -ac ^FAIL <<<"$out")"; grep -a ^FAIL <<<"$out" | sort; done; done
