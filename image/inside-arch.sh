# Run by inside-ns.sh, inside the new Arch (emulated).
P='pacman --disable-sandbox --noconfirm'
pacman-key --init; pacman-key --populate archlinuxarm
# the kernel comes from the laptop at each start; firmware for other machines is only weight
$P -Rdd linux-aarch64 linux-firmware $(pacman -Qq | grep '^linux-firmware-' | grep -v -e atheros -e whence)
$P -Syu --needed $(grep -v '^#' /tmp/packages)
userdel -r alarm; usermod -p '!*' root
# 5500: Android gives lower numbers its own meaning. The setup sets the password.
groupadd -g 5500 phone; useradd -m -u 5500 -g 5500 -G wheel,video,render,input,audio -s /bin/bash -c phone phone; passwd -l phone
cp -r /tmp/files/. /; chmod 440 /etc/sudoers.d/wheel; visudo -c
systemctl enable sshd sp1n-first-boot; systemctl disable systemd-networkd-wait-online 2>/dev/null || true  # wifi-on starts NetworkManager
echo s23 > /etc/hostname
# nothing secret or unique may be the same on two phones: these are all made anew at the first start
rm -rf /etc/pacman.d/gnupg /etc/ssh/ssh_host_* /var/lib/systemd/random-seed /var/lib/dbus/machine-id /var/cache/pacman/pkg/* /var/lib/pacman/sync/* /root/.bash_history
: > /etc/machine-id; find /var/log -type f -delete
