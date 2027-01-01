# sp1n
hold up wait i just hit the jackpot
[discord server for support](https://discord.gg/m3d2Wm5PxA)

Mainline **Linux 7.4** with **Arch Linux** and Plasma Mobile on a **Galaxy S23 Ultra**, started from Android with one menu.

The bootloader stays locked and nothing is flashed. sp1n stops Android's screen, loads a kernel module and jumps straight into the new
kernel. Restart the phone and Android is back, with your data.

```
git clone https://github.com/aubree-lat/sp1n
cd sp1n
./setup.sh
```

## Read this first

- It is made for **one phone and one Android build**: SM-S918 with kernel `5.15.197-android13-8-34343818-abS918USQU8GZIF`.
  Anything else is refused. Do not update Android if you want to keep using it.
- **You need root already**, through KernelSU, sp1n does not root for you, you may do so with [DFRoot](https://github.com/diabl0w/DFRoot).
- It is an experiment. It can crash the phone, and a crash while something is being written can cost data. **Back up first.**
- Rooting can trip Knox and end Samsung's warranty and some apps for good.
- Root that does not survive a restart is gone after each trip to Linux, and has to be turned on again by hand.

### Skipping the phone check: huge risk

*options → skip the phone check* starts on other models and builds too. It is off again every time you open the menu.

The check is the only real protection. The loader is not tied to a kernel version, so Android loads it on a build it does not fit, and
there it writes to the wrong places in memory. A helper module that runs earlier does refuse most other kernels, but by then One UI is
already closed, and it is a lucky catch rather than a promise. An S23 or S23+ with the very same kernel is still a different phone:
screen, battery, touch, power supplies and speakers are described here as the Ultra has them, and wrong values there can damage it.

## What works

| works | does not |
|---|---|
| screen at 1080p and 120 Hz, brightness | the eighth core: starting it resets the phone |
| touch, buttons, S Pen | microphones, cameras |
| graphics (Adreno 740, OpenGL and Vulkan) | mobile data and calls |
| Wi-Fi, Bluetooth | GPS, fingerprint reader |
| speakers | headphones over Bluetooth: never tried |
| battery level, charging, temperatures | |
| 7 of 8 cores, up to about 5.3 GB of memory | the rest of the memory |
| shell and network over USB | |

**Started on one S23 Ultra so far**, with an Arch that was already on it. The clean Arch image and the setup steps that install it have
not been tested on a phone yet.

## First-time setup

Needs a Linux computer with atleast 5 GB of free room, a USB cable, USB debugging on, and root allowed for the shell. `setup.sh` checks
for the programs it uses, then opens the menu. Choose **setup**:

1. **phone**: model, build and root are checked.
2. **download**: kernel, drivers and Arch, about 1.1 GB, checked against the sums in `release.json`. An interrupted download goes on.
3. **firmware**: copied from your own phone to your computer, together with the factory calibration of your speakers. Samsung's files
   are not in this repository. If the speaker files are missing, sound stays off.
4. **storage**: one file on Android's data partition, 16 to 128 GB. Nothing is repartitioned.
5. **arch**: written into that file, read back and compared.
6. **settings**: your password, time zone and, if you want, your SSH key.

Android keeps running during all of this. The user is called `phone`.

Then choose **start**. It takes about two minutes. *options → verbose* shows everything instead of just the bar.

`python3 sp1n.py --demo new` plays through all of it without a phone.

## Afterwards

**Going back to Android:** restart the phone, or hold power and volume down.

**Shell:** the *shell* button, over the USB cable.

**Network and SSH over USB:** the phone is `10.42.0.2`. With NetworkManager, once:

```
nmcli connection add type ethernet con-name sp1n-usb ethernet.mac-address 02:53:32:33:00:02 \
  ipv4.method shared ipv4.addresses 10.42.0.1/24 ipv6.method disabled
ssh phone@10.42.0.2
```

SSH takes keys only, never the password.

**Removing it:** in Android, with root. This deletes Arch and everything in it:

```
adb push phone/arch-spot.sh /data/local/tmp/
adb shell su -c "sh /data/local/tmp/arch-spot.sh remove"
rm -r ~/.local/share/sp1n ~/.config/sp1n.json
```

**If a start fails:** the menu shows what the phone said last. If the screen is frozen, hold power and volume down. Logs are in
`~/.local/share/sp1n/run`. They contain details about your phone, so look through them before posting one.

## Building it yourself

`build-release.sh` builds everything except Arch, and says at its top what it needs. `image/build-image.sh DIR` makes the Arch image,
without root. Then:

```
./make-release.py https://example.org/files phone-files.tar.zst arch.img.zst
SP1N_FILES=/folder/with/both ./setup.sh
```

| folder | |
|---|---|
| `sp1n.py`, `installer.py` | the menu and the first-time setup |
| `sp1n-run.sh`, `gen.py` | a start: prepares Android, describes the phone to Linux, jumps |
| `phone/` | what runs inside Android |
| `loader/` | the module that takes memory from Android and jumps |
| `kernel/` | patch, config and extra drivers |
| `startup/` | what runs in Linux before Arch, and starts the drivers |
| `image/` | recipe for the Arch image |

## Thanks

Made by aubree (aubree.wtf). Built on the Linux kernel, Arch Linux ARM, KernelSU, Linaro's
audioreach-topology, Details in [NOTICES.md](NOTICES.md).

GPL-2.0, without any warranty.
