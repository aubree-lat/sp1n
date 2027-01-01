# Run by build-image.sh, as the root of its own user namespace.
mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc
printf '%s' ':qa64:M::\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\xb7\x00:\xff\xff\xff\xff\xff\xff\xff\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff:'"$QEMU"':FC' > /proc/sys/fs/binfmt_misc/register
R=$W/root; rm -rf "$R"; mkdir "$R"; bsdtar -xpf "$W/$T" -C "$R"
mount --bind "$R" "$R"; mount -t proc proc "$R/proc"; mount -t tmpfs -o mode=755 tmpfs "$R/dev"; mount -t tmpfs tmpfs "$R/tmp"; mount -t tmpfs tmpfs "$R/run"
for n in null zero full random urandom tty; do touch "$R/dev/$n"; mount --bind /dev/$n "$R/dev/$n"; done  # not the whole /dev: package scripts change things there
ln -s /proc/self/fd "$R/dev/fd"; mkdir "$R/dev/shm"; mount -t tmpfs tmpfs "$R/dev/shm"
rm -f "$R/etc/resolv.conf"; printf 'nameserver 1.1.1.1\nnameserver 8.8.8.8\n' > "$R/etc/resolv.conf"
cp "$HERE/packages" "$R/tmp/"; cp -r "$HERE/files" "$R/tmp/files"
chroot "$R" /usr/bin/env -i HOME=/root LANG=C.UTF-8 PATH=/usr/bin TERM=dumb /bin/bash -e < "$HERE/inside-arch.sh"
umount "$R/tmp" "$R/run" "$R/proc"; umount -R "$R/dev"; umount "$R"
M=$(($(du -sm --apparent-size "$R" | cut -f1) * 115 / 100 + 600)); rm -f "$W/arch.img"
# without the newest ext4 features, which Android's tools do not know; the label is what the startup image looks for
mke2fs -q -t ext4 -b 4096 -m 1 -L arch-s23 -O ^orphan_file,^metadata_csum_seed -d "$R" "$W/arch.img" ${M}M
e2fsck -fn "$W/arch.img"; zstd -q -f -T0 -15 "$W/arch.img" -o "$W/arch.img.zst"; ls -l "$W/arch.img" "$W/arch.img.zst"; echo IMAGE-OK
