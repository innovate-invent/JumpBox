# Sourced by the USB checks: build the files of a small Linux machine for QEMU
# from the container's own tools and kernel, in ./root, and pack them.

# machine_files APE VERSION PROGRAM...: a shell, PROGRAMs with their
# libraries, the tools with which the APE's first start keeps its loader, the APE as /jumpbox.com, and an account for root whose key is
# ./key, also authorised.
machine_files(){
  local ape=$1 version=$2 p f; shift 2
  mkdir -p root/{bin,dev,proc,sys,tmp,keys,etc,root,lib/modules}
  cp "$ape" root/jumpbox.com; chmod +x root/jumpbox.com
  for p in bash sh mount cat sleep insmod head tail chmod rm "$@"; do
    f=$(readlink -f "$(command -v $p)"); cp "$f" root/bin/$p
    ldd "$f" | grep -o '/[^ ]*' | while read -r l; do mkdir -p "root$(dirname "$l")"; cp -Ln "$l" "root$l"; done
  done
  ssh-keygen -q -t ed25519 -N '' -f key; cp key.pub root/keys/authorized_keys
  echo 'root:x:0:0:root:/root:/bin/sh' > root/etc/passwd
  echo /bin/sh > root/etc/shells
}

# machine_modules VERSION MODULE...: the modules and what they need, listed in
# loading order in /lib/modules/order.
machine_modules(){
  local version=$1 m; shift
  modprobe -S "$version" -a --show-depends "$@" | awk '/^insmod/ && !seen[$2]++ {print $2}' > modules
  while read -r m; do cp "$m" root/lib/modules/; echo "/lib/modules/$(basename "$m")"; done < modules > root/lib/modules/order
}

# machine_init: /init, which mounts the system's filesystems, loads the
# modules and goes on with the commands on standard input.
machine_init(){
  { cat <<'I'
#!/bin/sh
export PATH=/bin HOME=/root
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev
mkdir() { /jumpbox.com mkdir "$@"; }
mkdir -p /dev/pts; mount -t devpts devpts /dev/pts
while read -r m; do insmod $m; done < /lib/modules/order
I
  cat; } > root/init
  chmod +x root/init
  (cd root && find . | cpio -o -H newc --quiet) > initrd
}

# machine_run VERSION OPTION...: start it, with its console in ./console.
machine_run(){
  local version=$1; shift
  qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 1G -display none -no-reboot \
    -kernel /boot/vmlinuz-$version -initrd initrd -append 'console=ttyS0 quiet panic=-1' \
    -serial file:console "$@"
}
