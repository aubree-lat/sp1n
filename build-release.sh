#!/bin/bash
# build-release.sh OUT: everything in the download except Arch (image/build-image.sh makes that). For people who build it themselves.
#   LINUX    unpacked linux 7.4 with kernel/s23ultra.patch applied     CLANG    folder with clang 23, ld.lld, llvm-*
#   KDIR SRCDIR CLANG14    Samsung's prepared kernel folder, its kernel_platform/common, and clang 14 (r450784e): the loader
#   SYSROOT  arm64 glibc and libdrm with headers                        ARCHROOT an unpacked arm64 Arch: bash, fastfetch, libraries
#   BUSYBOX  a static arm64 busybox (Alpine's busybox-static 1.38.0-r13)
set -e; H=$(dirname "$(readlink -f "$0")"); [ -n "$1" ] || { sed -n '2,7p' "$0"; exit 2; }; mkdir -p "$1"; O=$(readlink -f "$1"); S=$O/stage; L=usr/local/lib/qkx
: "${LINUX:?}" "${CLANG:?}" "${CLANG14:?}" "${KDIR:?}" "${SRCDIR:?}" "${SYSROOT:?}" "${ARCHROOT:?}" "${BUSYBOX:?}"
rm -rf "$S" "$O/root"; mkdir -p "$S" "$O/kernel" "$O/root"
export KBUILD_BUILD_USER=sp1n KBUILD_BUILD_HOST=sp1n
kmake() { PATH=$CLANG:$PATH make -C "$LINUX" O="$O/kernel" ARCH=arm64 LLVM=1 LLVM_IAS=1 HOSTCC=gcc HOSTCXX=g++ -j"$(nproc)" "$@"; }

echo "== kernel"; cp "$H/kernel/config" "$O/kernel/.config"; kmake -s olddefconfig; kmake -s Image modules
for m in "$H"/kernel/modules/*; do n=$(basename "$m"); mkdir -p "$O/mod-$n"; cp -r "$m/." "$O/mod-$n/"; kmake -s M="$O/mod-$n" modules; done
cp "$O/kernel/arch/arm64/boot/Image" "$S/"

echo "== loader"
for n in kexec fbprobe; do t=/tmp/sp1n-$n; rm -rf "$t" "$O/loader-$n"; cp -r "$H/loader/$n" "$t"; PATH=$CLANG14:$PATH make -s -C "$t" KDIR="$KDIR" SRCDIR="$SRCDIR" 2>&1 | grep -v 'undefined!' || true; mv "$t" "$O/loader-$n"; done  # built in /tmp: the module keeps the folder's name
"$CLANG14/llvm-strip" --strip-debug -o "$S/qkx23.ko" "$O/loader-kexec/qkx23.ko"; "$CLANG14/llvm-strip" --strip-debug -o "$S/fbprobe.ko" "$O/loader-fbprobe/fbprobe.ko"

echo "== programs"; cc() { "$CLANG/clang" --target=aarch64-linux-gnu --sysroot="$SYSROOT" -fuse-ld=lld -O2 -Wall --rtlib=libgcc -s "$@"; }
cc -I"$H/startup" "$H/startup/init.c" -o "$O/root/init"
cc -I"$H/startup" -I"$SYSROOT/usr/include/libdrm" "$H/phone/fbsetup.c" -ldrm -o "$S/fbsetup"
cc -static "$H/phone/spot.c" -o "$S/spot"
"$CLANG/clang" --target=aarch64-linux-gnu -O2 -fPIC -shared -nostdlib -fuse-ld=lld -Wl,-soname,use-gpu.so -o "$O/use-gpu.so" "$H/startup/use-gpu.c"
for l in ld-linux-aarch64.so.1 libc.so.6 libdrm.so.2; do cp -L "$ARCHROOT/usr/lib/$l" "$S/"; done

echo "== startup image"; R=$O/root; cp -r "$H/startup/root/." "$R/"; mkdir -p "$R"/{dev,proc,sys,run,tmp,mnt,var/log,usr/bin,usr/lib/busybox,usr/share/terminfo/{d,l,x}}; cp "$O/use-gpu.so" "$R/$L/"
for d in bin:usr/bin sbin:usr/bin lib:usr/lib; do ln -sfn "${d#*:}" "$R/${d%:*}"; done
for p in bash fastfetch; do cp "$ARCHROOT/usr/bin/$p" "$R/usr/bin/"; done; ln -sf bash "$R/usr/bin/sh"
cp "$BUSYBOX" "$R/usr/bin/busybox"; chmod 755 "$R/usr/bin/busybox"
for a in $(< "$H/startup/busybox-commands"); do ln -sf /usr/bin/busybox "$R/usr/lib/busybox/$a"; done
for a in $(< "$H/startup/busybox-bin"); do ln -sf busybox "$R/usr/bin/$a"; done
for t in d/dumb l/linux x/xterm-256color; do cp "$ARCHROOT/usr/share/terminfo/$t" "$R/usr/share/terminfo/$t"; done
"$H/startup/need-libs" "$ARCHROOT/usr/lib" "$R"
D() { cpp -nostdinc -I"$LINUX/scripts/dtc/include-prefixes" -undef -x assembler-with-cpp "$1" | dtc -q -@ -I dts -O dtb -o "$2"; }
while read -r d n; do mkdir -p "$R/$L/$d"; D "$H/startup/overlays/$n.dtso" "$R/$L/$d/$n.dtbo"; done < "$H/startup/overlays/where"
PATH=$CLANG:$PATH "$H/startup/drivers" "$O" "$R/$L"
(cd "$R"; find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet | xz --check=crc32 --lzma2=preset=9e,dict=1MiB) > "$S/startup.cpio.xz"

(cd "$S"; ls -l; tar --owner=0 --group=0 --sort=name -cf - -- * | zstd -q -f -19 -T0 -o "$O/phone-files.tar.zst"); echo RELEASE-OK
