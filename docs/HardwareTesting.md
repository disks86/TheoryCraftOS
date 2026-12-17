# Testing on a real machine

`scripts/hil-run.py` boots a build on a real computer, through a KVM over IP, and judges the run as `scripts/qemu-run.py` does for QEMU. It
is for what an emulator does not have: the firmware, the GPU, the NPU, the network card and the timing of the machine itself.

It is written for a GL.iNet GLKVM and the PiKVM software that is built on (`kvmd`). The KVM is the machine's USB drive, keyboard, screen
and, with a power board, its power button. The log does not go through the KVM: the kernel sends it over the machine's own network.

```
this computer  --- HTTPS: image, keys, reset, pictures --->  KVM  --- USB, HDMI, (ATX) --->  machine
this computer  <--- TCP 47110: the log, from the first line on ----------------------------  machine
```

## Setting up

1. **Cables.** The KVM's HDMI and USB go to the machine, and the machine's own network cable to a network from which it can reach this
   computer. The kernel gets its address by DHCP, and needs a driver for that network card. Without a connection the log is still read, but
   only at the end (see [Without a network](#without-a-network)).
2. **Log in**, in a terminal. The password is asked for and not kept; `~/.config/theorycraftos/hil.json` gets the session and the KVM's
   certificate, and is readable only by you. From then on no other certificate is accepted.

   ```
   scripts/hil-run.py login https://<address of the KVM>
   scripts/hil-run.py status
   ```

3. **Restarting the machine.** With an ATX power board on the KVM there is nothing to do. `status` says whether the
   machine is on; **a run forces a running machine off and starts it again**, so save what is open on it
   first. (Not its reset button: through a GLKVM that switched a Framework Desktop off and left it off.) Without one, choose one of:

   | `config --power` | What happens |
   |---|---|
   | `command --power-command 'ssh machine sudo systemctl reboot'` | A command on this computer. Works while the machine runs its usual system. |
   | `keys` | Ctrl+Alt+Delete, as the KVM's keyboard. |
   | `manual` | The runner asks you to restart it. |

   **Without a power board a hard hang needs a person at the machine.** A panic does not: the kernel restarts the machine itself.
4. **Starting from USB.** Either the firmware's boot order has USB first, or the runner presses the boot menu's key:

   ```
   scripts/hil-run.py config --boot-key F11 --boot-menu 'wait:2 ArrowDown Enter'
   ```

   `--boot-key` is pressed over and over from the restart on, `--boot-menu` once after that. `scripts/hil-run.py snapshot screen.jpg` shows
   which entry the menu has the drive at. With the word `attach` among the menu's keys the drive is plugged in at that point instead of
   before the restart (`'wait:2 attach wait:4 ArrowDown Enter'`), if it must not be there
   earlier. `click:X,Y` clicks at a place (percent of the screen's width and height). The boot menu of a
   Framework Desktop (F12) takes no keys from a GLKVM but does take its mouse: `--boot-key F12 --boot-menu 'wait:3 click:23,48'`.
5. **Secure Boot off.** The kernel is not signed, so the firmware would refuse it.
6. **The firewall** of this computer must let in TCP port 47110 from the machine (`config --port` for another one).

## A run

```
scripts/hil-run.py run --make --until 'Boot: .*starting the desktop'
scripts/hil-run.py run --until 'starting the desktop' --fail 'PANIC' --grep 'NPU|GPU' --timeout 300
```

The boot file goes onto the drive without its debugging information (about 370 of 420 MB), because the firmware reads all of it through the
KVM's USB link before the kernel starts. The build's own file is left whole.

The runner makes a 2 GB image as the installer would, uploads all of it, attaches it, restarts the machine and follows the log. A
`TCOS_AUTORUN` build, a selftest or a Wine test build ends by itself, as under QEMU.

| Exit status | | When |
|---|---|---|
| 0 | passed | A line matches `--until`, or the test said it passed |
| 1 | failed | A line matches `--fail`, or the test or the system ended without the expected line |
| 2 | timed out | No decision in `--timeout` seconds |
| 3 | hung | No sign of life for `--dead` seconds, or nothing logged for `--idle` seconds |
| 4 | crashed | A panic, or the machine started again by itself |
| 5 | not started | The kernel never connected and left no log, or the run could not begin |

`<build>/hil/` has `log.txt`, `screen.jpg` (the screen when the run was decided), `screen-shutdown.jpg` (if the system then failed to shut
down) and, with `--snapshot-every`, `screen-NNN.jpg`. `log-times.txt` is the log with two times for each line: the seconds from the restart, and the
seconds by the kernel's own clock. Its first line says when the kernel started and when the runner chose the drive in the firmware's boot menu. When the KVM has no picture, the runner sends the command "picture" and the kernel answers with
its own, read back from the screen's memory, on a second connection: then the file ends in `.png`. It shows what the kernel drew, not whether the
monitor gets a signal. It does not need the desktop to be alive, but it does need the network.

Afterwards the system is told to shut down, the drive is taken away, the image is deleted from the KVM, whatever was attached before is
attached again, and the machine restarts into its own system. A run that fails before it restarted the machine leaves the machine alone.
Only one run at a time can use the machine; `--wait-lock` waits for the other.

## What happens to the machine's own disks

Nothing: the kernel mounts only the disk it was started from. If the firmware does not say which one that is, it mounts none.
`--internal-disks` mounts them all, **for writing**. Use it only on a machine whose disks hold nothing of value.

This is about mounting. The drivers of the disks still start, and a test that writes to a raw disk, such as the installer's selftest, is
not held back.

## In the kernel

`src/HardwareTest/` is in every build and does nothing until the boot volume has `\hardware-test\request.txt`:

```
tcos-hardware-test 1
host=192.168.1.10
port=47110
token=<32 hexadecimal digits>
end=restart
disks=boot
panic-restart=60
```

`Service` reads it through the firmware, before the first line is logged. If it is damaged, the kernel says so and starts as
usual, except that it still mounts only the boot disk.

- **The log** is copied into a 1 MiB ring from the first line on. A connection that comes late, or again, gets what it has not had. If more
  than the ring holds was logged in between, the runner notes in its log how much is missing.
- **Each line** has the kernel's time in front: a byte 01h, its milliseconds as 8 hexadecimal digits, and a blank. The runner takes it off, so
  `log.txt` is the plain text; only the copy on the USB drive still has it.
- **The connection** is made by the kernel and begins with `TCOS-HARDWARE-TEST 1 <token> <position>`. The log follows from that position.
  A zero byte each second says that the machine is alive.
- **The runner may send** `restart` or `poweroff`, each on a line of its own, and nothing else. Both are an orderly shutdown.
- **A panic** cannot use the network. It stays on the screen for `panic-restart` seconds, where the runner photographs it (and reads it, if
  the KVM has OCR), and then the machine restarts.

The log is sent unencrypted. The token keeps another program from posing as the machine; it does not hide the log. Use a network you trust.

### Without a network

The log is also written to `/EFI/hardware-test/log.txt` on the USB drive. If the kernel has not connected within `--connect-timeout`
seconds, the runner reads that file from the KVM and judges it with the same expressions. If that has no decision either, the run is "not
started" and the log says how far the kernel got. A hang before the disk is mounted leaves only the picture of the screen.

## Testing the tester

`tests/hil_qemu.py` runs the real runner against `tests/fake_glkvm.py`, a pretend KVM whose machine is QEMU: the login, a good and a failing
run, a KVM without room, a panic, a freeze and a machine without a network. `tests/run_host_tests.sh HardwareTestTest` has the request's
parser, the commands and the ring.

If the KVM's page says "No HDMI signal" although the machine runs, and a power cycle of the machine does not help, restart the KVM itself
(this happened on a real GLKVM around the firmware's boot menu). It ends the login: run `scripts/hil-run.py login` again.

A boot with warnings ends with "Boot: 0 failures, N warnings" and not with "starting the desktop", so a run that only wants the end of the
hardware's start uses `--until 'Boot: (hardware ready|[0-9]+ failures)'`.

### What a real machine does that QEMU does not

- It has an IOMMU, which the firmware may have left translating. The kernel takes it over ([Iommu.md](Iommu.md)) and says so in a line "IOMMU". Lines
  "IOMMU: stopped PCI ..." mean that a driver gave its device memory that is not device memory. If nothing works, try a build with `-DTCOS_IOMMU=OFF`.
  If the firmware left it on, its drivers first let go of every disk, network, sound and USB device, for good: they work through the IOMMU, and one
  that is stopped without it may never return (an NVMe driver did not).
- Devices refuse USB requests they do not know (STALL). The endpoint then has to be restarted, or every later request to the device times out.
- USB devices need 100 ms and more to show up again after the controller was reset (`UsbBus::take_up_devices`).
- A USB controller that does not start has a line "USB: controller at PCI ..." with the reason, and its devices stay with the firmware.
- Reading the screen's memory is slow beyond anything QEMU shows: the boot console used to scroll by moving the picture, which took 2.7 seconds a line
  on a Framework Desktop, and the desktop appeared after 210 seconds. The console now draws the characters that change, and the framebuffer is mapped
  write-combining ("GPU: screen memory: ..."): 42 seconds, 26 of them before the network is up (the firmware included). Compare `log-times.txt` of two runs after such a change.
- The KVM shows the machine a second, empty USB drive. Asking it again and again whether it was ready cost 10 of those 42 seconds; a drive that
  answers "medium not present" is now left alone at once, and the desktop appears after about 31 seconds. A sleep of 200 us really takes a
  scheduler tick, so waits go by the clock, not by the sum of their sleeps (`WaitFor.hpp`).
- Where those 31 seconds go (Framework Desktop, by the kernel's own clock): 21 until the runner has chosen the drive in the firmware's boot menu
  (it presses the key for 18 seconds and waits 2 more, however early the menu is there), 2.7 while the firmware loads the kernel, and 7 in the kernel:
  2.3 until the network is up (1.8 of them starting USB), 2.8 until the desktop is started, 7.0 until the last line (2.0 of them waiting for
  the USB4 router, which did not answer then (it does now: the firmware had left its rings running); since then that happens on a thread of its own, `ThunderboltStartup.hpp`, and the last line but its own comes at 5.0). The runner counts from when it sees the machine on, about 3 seconds later than the processor does.
- The kernel may stop where QEMU never does. When neither the log nor the desktop's loop moves for 15 seconds, the log gets the main thread's
  call stack ("Main thread: quiet for 15 s, ...", five times at most), and the runner prints it with the names of the functions. Return
  addresses are picked off the stack, so a name may be a leftover of an earlier call.
- Seen on a Framework Desktop (Ryzen AI Max+ 395) in December 2026: the kernel reaches the desktop with its own drivers for NVMe, USB and the
  RTL8126A, finds the KVM's keyboard and mouse, and shuts down in order. The GLKVM's video capture sometimes sticks (the API shows a
  `real_resolution` but no signal, and pictures are refused with 503) until the KVM itself is restarted; neither the log nor the kernel's own pictures need it.
