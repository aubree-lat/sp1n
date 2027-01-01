# What is in here and where it comes from

sp1n itself is GPL-2.0 (see [LICENSE](LICENSE)). Files that say something else at their top keep that licence.

| part | from | licence |
|---|---|---|
| `kernel/s23ultra.patch`, `kernel/config` | changes to [Linux 7.4](https://kernel.org) | GPL-2.0 |
| `loader/kexec` | based on Raibatsu's `steamos-quest2-kexec` | GPL-2.0 |
| `kernel/modules/amp-driver` | register tables from Cirrus Logic's driver in Samsung's published kernel | GPL-2.0 |
| `kernel/modules/sound-card/topo-src` | Linaro's `audioreach-topology` | BSD-3-Clause |
| `kernel/modules/rosemary` | [microlift/rosemary](https://github.com/microlift/rosemary), two lines changed | see its `LICENSE` |
| the progress bar in `sp1n.py` and `installer.py` | Quadrux's installer, Copyright (c) 2026 CiderHQ contributors | MIT, below |
| `startup/ter16x32.h` | Terminus font as Linux carries it (`lib/fonts/font_ter16x32.c`) | GPL-2.0 |

## In the downloads

`phone-files.tar.zst`: the kernel (Linux 7.4 with `kernel/s23ultra.patch` and `kernel/config`), its drivers, the loader and the
programs of this repository, built by `build-release.sh`; bash, fastfetch and libraries unchanged from Arch Linux ARM; busybox 1.38.0
unchanged from Alpine Linux.

`arch.img.zst`: packages unchanged from [Arch Linux ARM](https://archlinuxarm.org), listed with their versions in
[image/installed](image/installed), put together by `image/build-image.sh`. Each package's licence is in `/usr/share/licenses` inside.
Sources: [Arch Linux](https://gitlab.archlinux.org/archlinux/packaging/packages), [Arch Linux ARM](https://github.com/archlinuxarm/PKGBUILDs), [Alpine](https://gitlab.alpinelinux.org/alpine/aports).

Samsung's, Qualcomm's and Cirrus Logic's firmware is **not** in here. The setup copies it from your own phone to your own computer.
