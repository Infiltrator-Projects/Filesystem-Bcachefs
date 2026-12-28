#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise the real upstream driver even when the host runner kernel no
# longer ships it. The guest has no network or access to host devices.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
base=$PWD
cp build/expected "$work/expected"
# Keep both original images read-only. The guest receives an independent,
# disposable third disk for native allocation and checkpoint publication.
build/test_offline ./build/BCACHEFS.so "$work/changed.img" 512 --prepare-linux
head -c 28651 build/expected > "$work/native.bin"
sha256sum build/data-{512,4096}.img > "$work/before"
cd "$work"
image=$(apt-cache depends linux-image-generic | awk '/Depends: linux-image-6[.]8[.]0-[0-9]+-generic$/ {print $2}')
test -n "$image"
ver=${image#linux-image-}
echo "Guest kernel $ver"
apt-get -o Acquire::Retries=3 download "$image" "linux-modules-$ver" "linux-modules-extra-$ver" busybox-static
mkdir -p packages root/{bin,sbin,dev,proc,sys,mnt,tmp,lib,usr/bin,usr/sbin}
for deb in ./*.deb; do dpkg-deb -x "$deb" packages; done
if [ ! -d packages/lib/modules ]; then ln -s usr/lib packages/lib; fi
depmod -b "$work/packages" "$ver"
busybox=$(find packages -name busybox -type f | head -1)
install -m755 "$busybox" root/bin/busybox
ln -s busybox root/bin/sh
mv expected root/expected
cp native.bin root/native.bin
printf KEEP >root/keep
: >root/load
for driver in virtio_pci virtio_blk crc32c_generic sha256_generic bcachefs; do
    modprobe -C "$work/root/tmp" --show-depends -d "$work/packages" -S "$ver" "$driver" >> modules
done
awk '$1=="insmod"&&!seen[$2]++{print $2}' modules > files
i=0
while read -r path; do
    i=$((i+1))
    case "$path" in
        *.zst) zstd -qdc "$path" > "root/lib/$i.ko";;
        *.xz) xz -dc "$path" > "root/lib/$i.ko";;
        *.ko) cp "$path" "root/lib/$i.ko";;
        *) exit 1;;
    esac
    echo "/bin/busybox insmod /lib/$i.ko" >>root/load
done <files
cat > root/init <<'INIT'
#!/bin/sh
set -eu
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
/bin/busybox --install -s
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
exec >/dev/console 2>&1
trap 'dmesg | tail -80; poweroff -f' EXIT
uname -r
. /load
for name in vda vdb; do
    for n in $(seq 1 20); do test -b "/dev/$name" && break; sleep 1; done
    size=$(cat "/sys/block/$name/queue/logical_block_size")
    mount -t bcachefs -o ro,nochanges "/dev/$name" /mnt
    ls -ln /mnt
    cmp /keep /mnt/blocker
    cmp /expected /mnt/payload.bin
    umount /mnt
    echo "KERNEL_READBACK_OK $size"
done
mount -t bcachefs -o rw /dev/vdc /mnt
cp /native.bin /mnt/FROMOS.BIN
sync
umount /mnt
mount -t bcachefs -o ro,nochanges /dev/vdc /mnt
cmp /native.bin /mnt/FROMOS.BIN
cmp /expected /mnt/payload.bin
cmp /keep /mnt/blocker
umount /mnt
echo "KERNEL_CHECKPOINT_OK"
trap - EXIT
poweroff -f
INIT
chmod +x root/init
(cd root && find . -print0 | cpio --null -o --format=newc --quiet | gzip -1 > ../initrd.gz)
timeout -k 5 180 qemu-system-x86_64 -machine accel=tcg -cpu max -m 1536 -smp 2 \
    -no-reboot -nodefaults -display none -serial stdio -net none \
    -kernel "packages/boot/vmlinuz-$ver" -initrd initrd.gz \
    -append "console=ttyS0 panic=-1 quiet" \
    -drive "file=$base/build/data-512.img,if=none,format=raw,readonly=on,id=d1" \
    -device virtio-blk-pci,drive=d1,logical_block_size=512,physical_block_size=512 \
    -drive "file=$base/build/data-4096.img,if=none,format=raw,readonly=on,id=d2" \
    -device virtio-blk-pci,drive=d2,logical_block_size=4096,physical_block_size=4096 \
    -drive "file=$work/changed.img,if=none,format=raw,id=d3" \
    -device virtio-blk-pci,drive=d3,logical_block_size=512,physical_block_size=4096 | tee serial.log
grep -F 'KERNEL_READBACK_OK 512' serial.log
grep -F 'KERNEL_READBACK_OK 4096' serial.log
grep -F 'KERNEL_CHECKPOINT_OK' serial.log
cd "$base"
sha256sum -c "$work/before"
echo "Linux checkpoint layout"
timeout -k 2 15 python3 tests/audit_native.py "$work/changed.img"
timeout -k 3 45 bcachefs fsck -n "$work/changed.img"
sha256sum "$work/changed.img" > "$work/digest"
for size in 512 4096; do
    timeout -k 5 60 build/test_offline ./build/BCACHEFS.so "$work/changed.img" "$size" --linux-checkpoint
done
sha256sum -c "$work/digest"
