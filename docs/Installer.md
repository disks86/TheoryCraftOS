# Installing TheoryCraftOS

TheoryCraftOS installs itself the way a Linux distribution does: start it from a USB stick, open **Start → Install TheoryCraftOS...**, choose
the computer's disk, and the wizard copies the running system onto it. The same wizard makes the USB stick in the first place, from a system
running anywhere (a virtual machine, another computer), and the build can make a stick image directly.

## The usual way

1. Make a USB stick:
   - from a running system: plug the stick in, open **Install TheoryCraftOS...**, choose the stick (listed as "USB stick or card") and
     install. Leave "Start this computer from the new disk" off: a stick is started from the computer's boot menu, not made its start-up disk.
   - from the build: `scripts/make-usb-image.sh` (configures and builds what it needs, then runs the `usb-image` target) makes
     `build/tcos-usb.img`, 4 GiB unless `--size` says otherwise (`--output` puts it elsewhere), checks its partition table and prints the
     `dd` command that writes it to a stick: `sudo dd if=build/tcos-usb.img of=/dev/sdX bs=4M conv=fsync status=progress`. Its partitions are the size of the image, not of the stick; install from a
     running system to use the whole stick.
2. Start the computer from the stick (its boot menu: often F12, F10 or Esc at power-on). The system runs from the stick: the stick's primary
   partition is `/`, and anything saved goes to the stick.
3. Open **Install TheoryCraftOS...**, choose the computer's disk, and install. With "Start this computer from the new disk" ticked the firmware
   gets a boot entry for it. When it is done, take the stick out and click **Restart Now**.

## The wizard

`src/Desktop/SystemInstaller.cpp`, a window of the desktop (`Desktop::open_system_installer()`), following
[UserInterfaceGuidelines.md](UserInterfaceGuidelines.md):

| Page | What it does |
|---|---|
| Welcome | Says what will happen, and that the chosen disk is erased. |
| Disk | Every disk of the machine but the ones the running system uses (`/` and `/EFI`), with its size, kind and the volumes on it. A disk under 2 GB cannot be chosen. Refresh lists them again (a stick plugged in meanwhile). |
| Options | "Copy my files, settings and installed programs" (off: the system only), and "Start this computer from the new disk" (on for a built-in disk, off for a stick; disabled when the firmware's variables cannot be written). |
| Confirm | A summary and a warning naming what is on the disk. Install is enabled only once "Erase this disk and install TheoryCraftOS" is ticked, and it is never the default button: Enter goes Back. |
| Installing | The stage, the file and a progress bar. Cancel stops at once while nothing has been written. From partitioning on it is Stop, which asks first ("Continue Installing" is the default) because the disk is then left empty. Closing the window asks the same. |
| Finished | What happened in words. After an installation: Restart Now and Finish. After a failure: < Back, to the disks, to try again. |

The work runs on a background thread (`Window::run_async`); the window stays responsive.

## What is installed

The install host (`src/SystemInstall.cpp`, `SystemInstallHost`) takes the chosen disk away from the file system (its volumes are unmounted;
open files make it refuse with "files are open"), runs the engine, writes the boot entry, and mounts whatever is on the disk afterwards.

The engine (`src/Install/`, shared with the build's `tools/InstallImage.cpp`):

1. **Measure** (`DiskInstaller`): the files are counted and their size, rounded to clusters, checked against the room the new volumes will
   have. Nothing is written yet, so a disk that is too small, a missing source or Cancel leaves the disk as it was.
2. **Partition** (`DiskLayout`): the old partition tables (MBR, both GPTs) are erased and a new GPT is written: the EFI system partition,
   512 MiB at 1 MiB, and the primary partition ("TheoryCraftOS", basic data) over the rest, aligned to 1 MiB and at most what FAT32 can
   address. Disk and partition GUIDs are random. 512- and 4096-byte sectors are supported.
3. **Format** (`Fat32Format`): both partitions FAT32 ("EFI" and "TCOS"), with the backup boot sector, FSInfo and a volume label, as
   `mkfs.fat` makes them.
4. **Copy**: each tree to its volume, with modification times and Windows attributes. Symbolic links and special files are skipped.
   - The system only: the boot volume (`/EFI` → the new ESP: the kernel `\EFI\BOOT\BOOTX64.EFI` and the microcode), and from the primary
     partition `/Windows/Windows/System32` (required), `SysWOW64`, `WinSxS` and `/Linux/lib/firmware` (when present). The registry of Windows
     programs (`System32/config`) is left behind: the new system starts with its own.
   - Everything: the boot volume and the whole primary partition, but not the folders of other volumes (USB sticks, other disks) or what
     lives only while the system runs (`/Linux/run`, `/Linux/tmp`).
5. **Finish**: the layout's folders are made on the new primary partition (`layout::create_folders`), and everything is flushed.

From step 2 on, a failure or Stop erases the partition tables again, so the disk shows as empty rather than as a system that would not
start.

**Boot entry** (`EfiBootOption`): `Boot####` = "TheoryCraftOS", `HD(1, GPT, <ESP GUID>, start, size)/File(\EFI\BOOT\BOOTX64.EFI)`, the short
form efibootmgr writes; an entry that already points at the same partition is reused, otherwise the first free number. It is put first in
`BootOrder`. The variables are written through the firmware's runtime services on the boot core (`kernel::firmware`).

**Which disk is "/"**: see [FileSystemLayout.md](FileSystemLayout.md#how-it-is-built). The kernel keeps the GPT GUID of the partition the
firmware loaded it from; that disk is mounted first and may be the root even when it is a USB stick.

## Testing

- `tests/run_host_tests.sh InstallerTest`: the layout, GPT (512 and 4096-byte sectors, the backup header), the FAT32 format (mounted by the
  OS's driver and checked by `fsck.fat`), whole installations onto memory disks (cancel before and after partitioning, a disk too small, a
  failing disk, a missing or unreadable source), and device paths and load options with truncation and bit flips.
- `tests/run_host_tests.sh GuiViewsTest` (`test_system_installer`): the wizard's pages against a pretend host.
- `tests/installer_qemu.sh [system|everything]`: the whole story under QEMU, with a build that installs on the first disk it offers
  (`TCOS_INSTALLER_SELFTEST`): onto a blank USB stick; then the stick alone starts the machine (the stick is `/`) and installs on a blank
  virtio disk; then that disk alone starts the machine.

## Limits

- Only GPT disks are made, and only UEFI machines start them (no BIOS boot).
- The ESP is 512 MiB: the kernel image must fit in it with the microcode.
- The partition the system started from is recognised only from a GPT Hard Drive node; started from an MBR disk, the root is the first
  built-in volume as before.
- The new system's primary partition is FAT32: at most 2 TiB of a disk with 512-byte sectors is used (8 TiB with 4096-byte sectors); the rest
  is left unpartitioned.
