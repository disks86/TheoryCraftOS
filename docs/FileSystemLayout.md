# Filesystem layout

The system filesystem (`SystemFileSystem`, the tree the file explorer and every program see) has a fixed layout. The paths are
named in [`src/FileSystem/SystemLayout.hpp`](../src/FileSystem/SystemLayout.hpp): use those names instead of spelling a path out.

| Path | What it is |
| --- | --- |
| `/` | The root of the filesystem: the primary partition (the first writable, non-boot volume on the disk the system started from, else the first built-in one). |
| `/EFI` | A mount of the EFI system partition. It is always called `EFI`, whatever its label says. `/EFI/hardware-test` is there only on the drive of a [hardware test](HardwareTesting.md): its request and its log. |
| `/Desktop` | Everything that is on the user's desktop. |
| `/Desktop/Downloads` | Default location for what the browser downloads from the internet. |
| `/Desktop/Documents` | Default location for spreadsheets, text files and similar documents. |
| `/Desktop/Pictures` | Default location for image files. |
| `/Desktop/Video` | Default location for video files. |
| `/Desktop/Audio` | Default location for audio files such as music. |
| `/Windows` | Root for Windows user-mode processes: they see its contents as `C:\`. `/Windows/Windows/System32` (`C:\Windows\System32`) holds the system libraries (`ntdll.dll`, `kernel32.dll`, `msvcrt.dll`, `advapi32.dll`, `ws2_32.dll` and stub-only user32, gdi32, ... see [WindowsUserMode.md](WindowsUserMode.md)), which the loader reads from there (the kernel does not carry them); any other DLL or program put there is found the same way. `/Windows/Windows/System32/config` (`C:\Windows\System32\config`) is where the kernel saves the registry of Windows programs (`Registry.tcos`: every key that is not volatile, written a few seconds after a change and at shutdown, read back at boot). |
| `/Linux` | Root for Linux processes: they see its contents as `/`. |
| `/AppStore` | Where applications keep the files they need. Each application has its own sub-folder, e.g. the browser's cache is `/AppStore/Browser/Cache` and the calendar's appointments are `/AppStore/Calendar/calendar.db` the to-do list is `/AppStore/Todo/todo.db`, the email application's messages are `/AppStore/Email/email.db`, the File Transfer application's saved sites and known servers are `/AppStore/FileTransfer/sites.db` and the copies of a server's files that are open for editing are in `/AppStore/FileTransfer/Edit/<n>/` (`kFileTransferEdits`), Remote Desktop's recent connections and view setting are `/AppStore/RemoteDesktop/settings.txt` (`kRemoteDesktopSettings`) and the pictures RDP servers asked it to keep between sessions (the persistent bitmap caches) are `/AppStore/RemoteDesktop/BitmapCache/<host>_<port>.cache` (`kRemoteDesktopBitmapCache`), the VPN connections, their encrypted secrets and the VPN servers whose identity was accepted are `/AppStore/Vpn/profiles.db` (`kVpnDatabase`), the App Manager keeps its copies of the AppMan catalog and of winget's package list in `/AppStore/AppMan/stats-appimages` and `/AppStore/AppMan/winget-packages`, and what it remembers of the Windows packages a setup program installed in `/AppStore/AppMan/Winget/<package>.txt` (the Windows Installer packages it installed are kept, as on Windows, in `C:\Windows\Installer`, which is `/Windows/Windows/Installer`: `kWindowsInstallerCache`) the Thunderbolt driver's device keys are `/AppStore/Thunderbolt/Keys/<uuid>` and the Bluetooth bonds (the keys of paired devices) are `/AppStore/Bluetooth/bonds.bin`, the sound server's remembered stream volumes are `/AppStore/PipeWire/stream-restore.bin` the last scheduled trim of the volumes is in `/AppStore/FileSystem/fstrim.state`, and the words the user added to the spelling checker's dictionary are in `/AppStore/Proofing/user-words.txt`. The AI assistant keeps its settings in `/AppStore/Assistant/settings.json` (`kAssistantSettings`), its conversations in `/AppStore/Assistant/Chats` (`kAssistantChats`), copies of the pictures and recordings attached to them in `/AppStore/Assistant/Attachments` (`kAssistantAttachments`) and each language model in `/AppStore/Assistant/Models/<model>/` (`kAssistantModels`): `model.json` and the model file in parts of at most 2 GiB (`model.000`, `model.001`, ...; `media.000`, ... for the part that sees or hears), since FAT32 files end at 4 GiB. The Maps application keeps its maps in `/AppStore/Maps` (`kMapsFolder`): `<map>.pmtiles` with a description `<map>.json` beside it (`<map>.part` while it is being downloaded), the list of maps that can be downloaded in `catalog.json` and the last view in `settings.json`. The Knowledge Base keeps its libraries in `/AppStore/KnowledgeBase` (`kKnowledgeFolder`): `<library>.zim`, or parts of 2 GiB (`<library>.zimaa`, `.zimab`, ...) for one of more than 4 GiB, with a description `<library>.json` beside it, the lists of what can be downloaded in `collections.json`, `wikipedia.json` and `drug-labels.json`, bookmarks in `settings.json` and copies of documents opened in other programs in `Opened`; `<library>.part`, `.made`, `.runs` and `.index` are there only while a library is downloaded or made. Education keeps its courses in `/AppStore/Education` (`kEducationFolder`): the tables of contents in `content/databases/<channel>.sqlite3` and the files in `content/storage/a/b/<md5>.<ending>` (the names Kolibri gives them), what has not arrived whole in `Downloads`, the progress of each learner in `Learners/<learner>.json`, the classes with their lessons and quizzes in `classes.json`, and `channels.json`, `files.list`, `queue.json` and `settings.json`. The Bible program keeps the modules that were added to it in `/AppStore/Bible/Modules` (`kBibleModules`), the user's study notes in `/AppStore/Bible/Study Notes.cmtx` (`kBibleNotes`) and its settings in `/AppStore/Bible/settings.txt` (`kBibleSettings`). |

## Inside `/Windows` and `/Linux`

Both roots are created with the folders a fresh installation of the system has (`kWindowsFolders`, `kLinuxFolders`). Windows processes
see `/Windows` as `C:\`:

| Path | Seen as |
| --- | --- |
| `/Windows/Program Files`, `/Windows/Program Files (x86)` | `C:\Program Files`, `C:\Program Files (x86)` (each with `Common Files`) |
| `/Windows/ProgramData` | `C:\ProgramData` |
| `/Windows/Users` | `C:\Users` with `Default` and `Public` (`Desktop`, `Documents`, `Downloads`, `Music`, `Pictures`, `Videos`) |
| `/Windows/Windows` | `C:\Windows` with `Fonts`, `Logs`, `Temp`, `System32` (`drivers`, `config`), `SysWOW64` and `WinSxS` (the store of side-by-side assemblies: `manifests\<assembly>.manifest` and the folder `<assembly>` with its files) |

Linux processes see `/Linux` as `/`, with the Filesystem Hierarchy Standard folders: `bin`, `boot`, `dev`, `etc`, `home`, `lib`, `lib64`,
`media`, `mnt`, `opt`, `proc`, `root`, `run`, `sbin`, `srv`, `sys`, `tmp`, `usr` (`bin`, `include`, `lib`, `lib64`, `local`, `sbin`, `share`)
and `var` (`cache`, `lib`, `log`, `tmp`). `dev`, `proc` and `sys` are plain empty folders for now; the kernel answers a few names under `/dev` itself (`null`, `zero`, `random`, `urandom`, `tty`, and `dxg`: the
kernel-mode Direct3D layer, see [Vulkan.md](Vulkan.md)) without files behind them. The kernel's X server listens at `/tmp/.X11-unix/X0`
(`/Linux/tmp/.X11-unix/X0`, `kX11SocketFolder`; see [X11.md](X11.md)), which it makes at start. The kernel's Wayland compositor listens at `/run/user/0/wayland-0` (`XDG_RUNTIME_DIR` and `WAYLAND_DISPLAY` of every
Linux program; `/Linux/run/user/0/wayland-0`, `kRuntimeFolder`; see [Wayland.md](Wayland.md)), also made at start, and the kernel's PipeWire listens there too, at `pipewire-0` and `pulse/native` (see
[PipeWire.md](PipeWire.md)). The kernel's SSH key agent listens at `/run/user/0/ssh-agent.socket` (`SSH_AUTH_SOCK`, `kSshAgentSocket`). The kernel's D-Bus session bus is at `/run/user/0/bus` (`DBUS_SESSION_BUS_ADDRESS`, `kSessionBusSocket`) and its system bus
at the standard `/run/dbus/system_bus_socket` (`/Linux/run/dbus`, `kSystemBusFolder`; see [DBus.md](DBus.md)). The buses start services from the
standard `dbus-1/services` and `dbus-1/system-services` folders (`kSessionServicesFolder`, ...), and run a service's systemd unit from
`/etc/systemd/{system,user}` or `/usr/lib/systemd/{system,user}` (`kSystemUnitsFolder`, ...). Use the `kWindows*` and `kLinux*`
constants for the places programs are installed (`kWindowsSystem32`, `kLinuxBin`, ...).

Installed applications appear in the desktop's Start menu as "Name (Windows)" or "Name (Linux)" (`src/Desktop/InstalledApps.hpp`). They are found
the way those systems' own menus find them: Windows shortcuts (`.lnk`) under `/Windows/ProgramData/Microsoft/Windows/Start Menu/Programs`
(`kWindowsStartMenuPrograms`) and each user's `AppData/Roaming/Microsoft/Windows/Start Menu/Programs` (`kWindowsUserStartMenuPrograms`), and Linux
desktop entries (`.desktop`) under `/usr/share/applications`, `/usr/local/share/applications` and root's `~/.local/share/applications`
(`kLinuxApplications`, `kLinuxLocalApplications`, `kLinuxRootApplications`). An installer that puts its shortcut or desktop entry there is listed
the next time the Start menu opens; only entries whose program is a PE or ELF file on the disk are shown, and uninstallers are left out.

Device firmware follows the Linux convention: `/Linux/lib/firmware` (`kLinuxFirmware`), seen by Linux processes as `/lib/firmware`. The Intel NPU driver reads
`/Linux/lib/firmware/intel/vpu/vpu_<generation>_v1.bin` (`kLinuxFirmwareIntelVpu`),
the AMD one `/Linux/lib/firmware/amdnpu/<id>_<revision>/npu_7.sbin` or `npu.sbin` (`kLinuxFirmwareAmdNpu`; see [AmdNpu.md](AmdNpu.md)).
The other drivers read `/firmware/<name>` (`kFirmware`), which the user makes when one is needed. All of them fall back to the files the system comes with, in
`/EFI/firmware` on the boot volume (`kBootFirmware`, the repository's `firmware` folder), so these folders are only for other versions and for files the system does not carry.

A Linux process also sees the Windows tree at `/mnt/c` (`kLinuxWindowsDrive`), as under WSL: `/mnt/c/Users/Public` is the Windows process's
`C:\Users\Public`, with names compared without regard to case as Windows does. It is the one place the two views overlap, so that files and unix
sockets (`src/Process/UnixSockets.hpp`) one kind of program makes are there for the other. `/mnt` itself stays a plain folder of `/Linux`;
`c` is not listed in it.

The user's files are there for it too, at `/mnt/desktop` (`kLinuxDesktopDrive`): `/mnt/desktop/Documents/a.txt` is `/Desktop/Documents/a.txt`, so a file
the desktop hands a Linux program (dropped on its window, `src/Wayland/WaylandDragBridge.cpp`) is one it can open. `layout::linux_view_of()` and
`layout::system_path_of_linux()` translate paths between the two views.

Windows processes see the user's files at `C:\Users\Public\Desktop` (`kWindowsDesktopFolder`), where Windows keeps the files every user's desktop
shows: `C:\Users\Public\Desktop\Documents\a.txt` is `/Desktop/Documents/a.txt` (names compared without regard to case), so a file dropped on a
Windows program's window is one it can open. It is a mount: the folder of that name in `/Windows` is hidden by it (a Linux process's
`/mnt/c/Users/Public/Desktop` is `/Desktop` too). `layout::windows_view_of()` and `layout::system_path_of_windows()` translate paths.

Other volumes (USB sticks, network shares) are folders of `/` named by their label.

The assistant's ComfyUI tools use ComfyUI's own Linux installation folder `/Linux/opt/ComfyUI` (`kComfyUIFolder`): models go under
`/Linux/opt/ComfyUI/models/<directory>/` (`kComfyUIModels`), input files a workflow uploads are read from `/Linux/opt/ComfyUI/input` (`kComfyUIInput`) or the
matching `/Desktop/Pictures`, `/Desktop/Video` and `/Desktop/Audio` folders (or `/Desktop` directly), and ComfyUI's own outputs live in
`/Linux/opt/ComfyUI/output` (`kComfyUIOutput`). Downloaded workflow templates are the user's documents and go
in `/Desktop/Documents/ComfyUI` (`kComfyUIWorkflows`). These folders are made when they are first needed; they are not part of the base layout.

## Rules for new code

- A default save location comes from the table above: browser downloads go to `/Desktop/Downloads`, documents to
  `/Desktop/Documents`, and so on. Use the constants in `filesystem::layout`, not string literals.
- An application stores its own files (caches, settings, databases, state) under `/AppStore/<Application>/`, never directly in `/` or in
  another application's folder. `layout::app_store_path()` builds the path and `layout::create_app_folder()` makes the folder.
- Do not create new top-level folders in `/`. If something does not fit the table, extend the table (this file and `SystemLayout.hpp`)
  in the same change.
- Windows and Linux processes get a view of their own root (`/Windows` as `C:\`, `/Linux` as `/`). Translate paths at the system-call
  boundary; a process must not be able to name a path outside its root (a Linux process's `/mnt/c` and `/mnt/desktop` and a Windows process's `C:\Users\Public\Desktop` are the only ways out of their own).
- `/EFI` is a mount, not a folder of the primary partition. Do not create an `EFI` folder on the primary partition (it would be hidden by
  the mount).

## How it is built

`SystemFileSystem` mounts every volume on the machine. A volume that has an `/EFI` folder is the boot partition and is mounted as
`EFI`; the first writable volume that is not a boot partition becomes the root volume, and the folders of the table (except
`/EFI`) are created on it when they are missing (`layout::create_folders()`). Existing folders and their contents are left alone.

The disk the system started from is mounted first, so its volumes win: at start-up the kernel asks the firmware for the device path of the
partition it was loaded from and keeps that partition's GPT GUID (`hardware::boot_partition()`, logged as "Boot: started from GPT partition
N"). A volume on that disk may be the root even when the disk is removable, which is how a USB stick made by the installer runs as a whole
system ([Installer.md](Installer.md)). Volumes on other removable disks never become the root. When the firmware names no GPT partition
(an MBR disk, the build's QEMU folder drive), the first writable built-in volume is the root, as before.

With no primary partition (a machine with only the EFI partition, or no usable storage) the root is read-only and lists the volumes. On a
machine with no storage at all the in-memory fallback volume `Memory` holds the same folders itself (`/Memory/Desktop/...`); its contents
are lost at power-off.

## The primary disk image

The build makes `primary.img` (the `primary` target, part of the default build): a FAT32 volume that already holds the files an installed system has on its root volume, today the
three libraries in `/Windows/Windows/System32`. `tools/PrimaryImage.cpp` fills it with the OS's own FAT driver (`scripts/make-primary-image.sh` creates the volume with `mkfs.fat`
the first time). An existing image keeps its files, so the disk the OS writes to survives rebuilds; the build only puts the libraries on it again. The run targets and
`scripts/qemu-debug.sh` attach it as the primary disk. The size is `TCOS_PRIMARY_IMAGE_SIZE` (10G; the file is sparse. An image that exists keeps its files; one smaller than that is grown, its files copied onto a new volume of the wanted size with mtools, and a build folder that still has the old 256M cached is moved to 10G). A system without this disk has no Windows libraries, and Windows programs
that need them report that they cannot load them. The boot-time user-mode demo (`TCOS_USERMODE_DEMO`) has no disk and writes copies of the libraries into its RAM file system.
