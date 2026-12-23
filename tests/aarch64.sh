# Runs in the test container; expects the APE in /out.
cp /out/jumpbox.com /tmp/jumpbox; Q="qemu-aarch64 /opt/cosmocc/bin/ape-aarch64.elf /tmp/jumpbox"
$Q uname -m; $Q seq 2; $Q sha256sum /etc/hostname; sha256sum /etc/hostname
cd /tmp; $Q mkfifo ap && ls -l ap; TZ=Europe/Berlin $Q date -d @0
cp jumpbox echo.exe; qemu-aarch64 /opt/cosmocc/bin/ape-aarch64.elf ./echo.exe dispatch-ok
echo a > tf; (timeout 3 $Q tail -f tf & sleep 1; echo b >> tf; wait)
