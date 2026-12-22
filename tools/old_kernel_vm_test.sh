#!/usr/bin/env bash
# Runs a Linux x86_64 build's tests on an older kernel, booted under qemu,
# as no runner has one: a container shares the host's kernel. The kernel is
# one of Ubuntu's mainline builds, pinned below; the test binaries, the
# shared libraries they load and busybox go in an initramfs, so the kernel
# needs no modules and no shared folder. Its init runs each test as ctest
# would (its environment, timeout and skip code), all but those labelled
# "host" and the "_linux<kernel>" runs, which stand in for older kernels
# with seccomp and are not needed on a real one.
#
# Usage: tools/old_kernel_vm_test.sh <build dir> <4.19|5.4|5.10> [cache dir]
# OLD_KERNEL_TESTS=<regex> runs only the tests it matches (ctest -R), and
# OLD_KERNEL_VERBOSE=1 prints what each passing test wrote too.
# Needs qemu-system-x86_64 (KVM if /dev/kvm can be opened, else much slower
# emulation), dpkg-deb, cpio, busybox, python3 and ctest. The kernel package
# is downloaded to the cache dir (a temporary one if none is given) and its
# sha256 checked.

set -euo pipefail

# 5.10 is a point release from before its stable series took a backport of
# io_uring from a later series (after 5.10.130), after which it has what 5.11
# and 5.15 added: 5.10.276 reports EXT_ARG and the timeout clocks.
declare -A KERNEL_DEB=(
  [4.19]=v4.19.325/amd64/linux-image-unsigned-4.19.325-0419325-generic_4.19.325-0419325.202412051126_amd64.deb
  [5.4]=v5.4.293/amd64/linux-image-unsigned-5.4.293-0504293-generic_5.4.293-0504293.202505020720_amd64.deb
  [5.10]=v5.10.130/amd64/linux-image-unsigned-5.10.130-0510130-generic_5.10.130-0510130.202207121545_amd64.deb
)
declare -A KERNEL_SHA256=(
  [4.19]=1c7c0802ece7ccc96628dc65196c1db850605593f2468a4031af75d0b70bf6e2
  [5.4]=b3ccd6dc43505a15846707bdfef97020c12f5d1548308d545fbce389410a31fd
  [5.10]=bbf87065fc091782cff8881040f899b377c8f78ad842ee387da808fd30027480
)

build=$(realpath "$1")
kernel=$2
if [ -z "${KERNEL_DEB[$kernel]:-}" ]; then
  echo "unknown kernel $kernel (have: ${!KERNEL_DEB[*]})" >&2
  exit 2
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cache=${3:-$work}
mkdir -p "$cache"

# The kernel, checked: a bad download is removed, so a cache never keeps it.
deb=$cache/$(basename "${KERNEL_DEB[$kernel]}")
if [ ! -f "$deb" ]; then
  curl -fsSL -o "$deb.part" "https://kernel.ubuntu.com/mainline/${KERNEL_DEB[$kernel]}"
  mv "$deb.part" "$deb"
fi
if ! echo "${KERNEL_SHA256[$kernel]}  $deb" | sha256sum -c --quiet -; then
  rm -f "$deb"
  exit 1
fi
dpkg-deb --fsys-tarfile "$deb" | tar -x -O --wildcards './boot/vmlinuz-*' > "$work/vmlinuz"

# Copy a program into the root, with the shared libraries it loads at the
# paths it loads them from.
root=$work/root
mkdir -p "$root"/{bin,dev,proc,sys,tmp,t}
with_libs() {
  cp "$1" "$root/$2"
  ldd "$1" | grep -oE '/[^ ]+' | while read -r lib; do
    mkdir -p "$root/$(dirname "$lib")"
    cp -n "$lib" "$root/$lib"
  done
}
with_libs "$(command -v busybox)" bin/busybox
for tool in sh mount ip timeout poweroff cat uname env; do ln -s busybox "$root/bin/$tool"; done

# The tests, as ctest lists them: one line each of name, timeout, skip code,
# environment and command, the binary copied in under its name.
ctest --test-dir "$build" --show-only=json-v1 -LE host ${OLD_KERNEL_TESTS:+-R "$OLD_KERNEL_TESTS"} > "$work/tests.json"
python3 - "$work/tests.json" "$root" > "$root/tests" <<'EOF'
import json, os, re, shlex, shutil, sys
tests = json.load(open(sys.argv[1]))["tests"]
for t in tests:
    if re.search(r"_linux[0-9.]+$", t["name"]):
        continue
    props = {p["name"]: p["value"] for p in t.get("properties", [])}
    exe, args = t["command"][0], t["command"][1:]
    shutil.copy(exe, os.path.join(sys.argv[2], "t", os.path.basename(exe)))
    env = " ".join(shlex.quote(e) for e in props.get("ENVIRONMENT", []))
    cmd = " ".join(shlex.quote(a) for a in ["/t/" + os.path.basename(exe)] + args)
    print(t["name"], int(float(props.get("TIMEOUT", 120))), props.get("SKIP_RETURN_CODE", -1), env or "-", cmd, sep="\t")
EOF
cut -f5 "$root/tests" | awk '{print $1}' | sort -u | while read -r exe; do
  ldd "$root$exe" | grep -oE '/[^ ]+' | while read -r lib; do
    mkdir -p "$root/$(dirname "$lib")"
    cp -n "$lib" "$root/$lib"
  done
done
# glibc's "backtrace" loads libgcc_s itself, so no ldd lists it; the loader
# finds it, as on the host, through the host's cache.
gcc_s=$(ldconfig -p | awk '/libgcc_s\.so\.1 .*x86-64/ { print $NF; exit }')
mkdir -p "$root/$(dirname "$gcc_s")" "$root/etc"
cp -n "$gcc_s" "$root/$gcc_s"
cp /etc/ld.so.cache "$root/etc/"

cat > "$root/init" <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mount -t tmpfs tmp /tmp
ip link set lo up
echo "kernel $(uname -r)"
pass=0 fail=0 skip=0
tab=$(printf '\t')
while IFS="$tab" read -r name limit skip_rc envs cmd; do
  [ "$envs" = - ] && envs=
  cd /tmp
  eval "timeout $limit env $envs $cmd" > /tmp/out 2>&1
  rc=$?
  if [ $rc -eq 0 ]; then pass=$((pass + 1)); echo "ok    $name"; [ -e /verbose ] && cat /tmp/out
  elif [ $rc -eq "$skip_rc" ]; then skip=$((skip + 1)); echo "skip  $name"
  else fail=$((fail + 1)); echo "FAIL  $name (exit $rc)"; cat /tmp/out; fi
done < /tests
echo "old-kernel-result pass=$pass fail=$fail skip=$skip"
poweroff -f
EOF
chmod +x "$root/init"
if [ -n "${OLD_KERNEL_VERBOSE:-}" ]; then touch "$root/verbose"; fi
(cd "$root" && find . | cpio -o -H newc --quiet | gzip -1) > "$work/initrd.gz"

accel=(-cpu max)
if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then accel=(-enable-kvm -cpu host); fi
timeout 1800 qemu-system-x86_64 "${accel[@]}" -smp 2 -m 2G -nographic -no-reboot \
  -kernel "$work/vmlinuz" -initrd "$work/initrd.gz" \
  -append "console=ttyS0 panic=-1 quiet rdinit=/init" | tr -d '\r' | tee "$work/console.log"

result=$(grep -o 'old-kernel-result .*' "$work/console.log" || true)
if [ -z "$result" ]; then
  echo "::error::the tests did not finish on Linux $kernel"
  exit 1
fi
case $result in *" fail=0 "*) ;; *) exit 1 ;; esac
