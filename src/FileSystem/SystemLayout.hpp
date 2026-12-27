/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The layout of the system filesystem (the tree SystemFileSystem presents). Code that needs one of these places uses the names here
// instead of spelling the path out, so the layout can be followed and changed in one place. See docs/FileSystemLayout.md.
//
//   /                  the root: the primary partition (the first writable, built-in, non-boot volume)
//   /EFI               a mount of the EFI system partition (not a folder of the primary partition)
//   /Desktop           everything on the user's desktop
//   /Desktop/Downloads where the browser puts what it downloads
//   /Desktop/Documents spreadsheets, text files and the like
//   /Desktop/Pictures  image files
//   /Desktop/Video     video files
//   /Desktop/Audio     audio files such as music
//   /Windows           the root of Windows user-mode processes: they see its contents as the C: drive
//   /Linux             the root of Linux processes: they see its contents as /
//   /AppStore          one sub-folder per application for the files it keeps (the browser's cache is /AppStore/Browser/Cache)
//
// Inside /Windows is the usual Windows tree (Program Files, Program Files (x86), ProgramData, Users, Windows\System32, ...) and inside /Linux
// the usual FHS tree (bin, etc, home, usr/bin, var/log, ...); the lists are kWindowsFolders and kLinuxFolders below.
//
// Volumes other than those above (USB sticks, network shares) are folders of "/" named by their label.
#pragma once
#include "FileSystem/IFileSystem.hpp"
#include "FileSystem/Path.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace filesystem::layout {

inline constexpr const char* kEfi = "/EFI";
inline constexpr const char* kDesktop = "/Desktop";
inline constexpr const char* kDownloads = "/Desktop/Downloads";
inline constexpr const char* kDocuments = "/Desktop/Documents";
inline constexpr const char* kPictures = "/Desktop/Pictures";
inline constexpr const char* kVideo = "/Desktop/Video";
inline constexpr const char* kAudio = "/Desktop/Audio";
inline constexpr const char* kWindows = "/Windows";
inline constexpr const char* kLinux = "/Linux";
inline constexpr const char* kAppStore = "/AppStore";

// The system database: where the OS and its programs keep their settings (the "System" application's folder in the AppStore).
inline constexpr const char* kSystemDatabase = "/AppStore/System/system.db";

// The calendar application's appointments (the "Calendar" application's folder in the AppStore).
inline constexpr const char* kCalendarDatabase = "/AppStore/Calendar/calendar.db";

// The to-do application's items (the "Todo" application's folder in the AppStore).
inline constexpr const char* kTodoDatabase = "/AppStore/Todo/todo.db";

// The email application's messages and folders (the "Email" application's folder in the AppStore).
inline constexpr const char* kEmailDatabase = "/AppStore/Email/email.db";

// The File Transfer application's saved sites and the servers whose identity was accepted (the "FileTransfer" application's folder in the AppStore).
inline constexpr const char* kFileTransferDatabase = "/AppStore/FileTransfer/sites.db";
// Where File Transfer keeps the copies of a server's files that are being edited (each in a numbered folder of its own; emptied when the window closes).
inline constexpr const char* kFileTransferFolder = "/AppStore/FileTransfer";
inline constexpr const char* kFileTransferEdits = "/AppStore/FileTransfer/Edit";

// Remote Desktop's settings: the recent connections (protocol, computer, user name; never a password) and the view (actual size or scaled to the
// window). The "RemoteDesktop" application's folder in the AppStore; desktop::RemoteDesktopSettings.
inline constexpr const char* kRemoteDesktopFolder = "/AppStore/RemoteDesktop";
inline constexpr const char* kRemoteDesktopSettings = "/AppStore/RemoteDesktop/settings.txt";
inline constexpr const char* kRemoteDesktopSettingsNew = "/AppStore/RemoteDesktop/settings.txt.new";   // (written first, then put in its place)
// The pictures RDP servers asked to be kept between sessions (the persistent bitmap caches), one file per server: <host>_<port>.cache
// (network::remote::rdp::PersistentBitmapStore).
inline constexpr const char* kRemoteDesktopBitmapCache = "/AppStore/RemoteDesktop/BitmapCache";

// The VPN connections the user set up, their secrets (encrypted under the user's master password) and the VPN servers whose identity was
// accepted (the "Vpn" application's folder in the AppStore; network::vpn::VpnProfiles).
inline constexpr const char* kVpnDatabase = "/AppStore/Vpn/profiles.db";

// The App Manager (the AppImage package manager, src/Desktop/AppMan): its copy of the AppMan catalog (the "AppMan" application's folder in the AppStore).
// The programs it installs live in the Linux world, laid out as AppMan ("am") lays them out: /opt/<app>/ (the AppImage, its version and remove files,
// icons/<app>), a desktop entry in /usr/local/share/applications/<app>-AM.desktop and a link in /usr/local/bin.
inline constexpr const char* kAppManFolder = "/AppStore/AppMan";
inline constexpr const char* kAppManCatalog = "/AppStore/AppMan/stats-appimages";
inline constexpr const char* kLinuxOpt = "/Linux/opt";
inline constexpr const char* kLinuxLocalBin = "/Linux/usr/local/bin";
// Its copy of winget's package list (the Windows applications, src/Desktop/AppMan/WingetCatalog.hpp), and where it installs those: winget's own folder for
// portable packages installed for every user, C:\Program Files\WinGet\Packages\<PackageIdentifier>_<source>, with a shortcut in the Start menu.
inline constexpr const char* kWingetCatalog = "/AppStore/AppMan/winget-packages";
inline constexpr const char* kWindowsWingetPackages = "/Windows/Program Files/WinGet/Packages";
// What it remembers of the packages a setup program installed (one file per package: what was installed and how it is uninstalled; the registry, where
// Windows keeps that, does not outlast a restart here), and where it downloads a setup program to before running it (winget's %TEMP%\WinGet).
inline constexpr const char* kWingetRecords = "/AppStore/AppMan/Winget";
inline constexpr const char* kWindowsWingetTemp = "/Windows/Windows/Temp/WinGet";
// Where Windows Installer keeps the packages (.msi) of the products it installed, to change or remove them with later (C:\Windows\Installer), and
// unpacks the programs a package runs while it installs. The App Manager's Windows Installer engine (src/Msi) does the same.
inline constexpr const char* kWindowsInstallerCache = "/Windows/Windows/Installer";

// The Thunderbolt driver's one-time keys, one file of 32 bytes per device named by its UUID in hex (the "Thunderbolt" application's folder in the AppStore).
inline constexpr const char* kThunderboltKeys = "/AppStore/Thunderbolt/Keys";
// The USB4 devices the user allowed PCIe to (always allow): one line per device, its 64-bit router unique id in hex (the same application's folder).
inline constexpr const char* kThunderboltApproved = "/AppStore/Thunderbolt/Approved";

// The Bluetooth bonds: the keys of the devices this machine has paired with, one file (the "Bluetooth" application's folder in the AppStore).
inline constexpr const char* kBluetoothBonds = "/AppStore/Bluetooth/bonds.bin";

// When the volumes were last trimmed by the schedule (FileSystem/TrimSchedule; the "FileSystem" application's folder in the AppStore).
inline constexpr const char* kFstrimFolder = "/AppStore/FileSystem";
inline constexpr const char* kFstrimState = "/AppStore/FileSystem/fstrim.state";

// The sound server's remembered stream volumes (PipeWire's module-stream-restore, src/PipeWire/StreamRestore; the "PipeWire" application's folder).
inline constexpr const char* kPipeWireFolder = "/AppStore/PipeWire";
inline constexpr const char* kStreamRestore = "/AppStore/PipeWire/stream-restore.bin";

// The words the user added to the spelling checker's dictionary, one a line (Proofing/ProofingService; the "Proofing" application's folder).
inline constexpr const char* kProofingFolder = "/AppStore/Proofing";
inline constexpr const char* kUserDictionary = "/AppStore/Proofing/user-words.txt";

// The local AI assistant (src/Ai; the "Assistant" application's folder): its settings, the conversations, and the language models it runs, each in a
// folder of its own (Ai/ModelStore.hpp).
inline constexpr const char* kAssistantFolder = "/AppStore/Assistant";
inline constexpr const char* kAssistantSettings = "/AppStore/Assistant/settings.json";
inline constexpr const char* kAssistantChats = "/AppStore/Assistant/Chats";
inline constexpr const char* kAssistantAttachments = "/AppStore/Assistant/Attachments";      // copies of the pictures and recordings in conversations
inline constexpr const char* kAssistantModels = "/AppStore/Assistant/Models";
// The local ComfyUI installation (a Linux program under /Linux/opt/ComfyUI; Ai/ComfyUI.hpp): its models, inputs and outputs, and where the assistant keeps
// the ComfyUI workflows it downloads for the user.
inline constexpr const char* kComfyUIFolder = "/Linux/opt/ComfyUI";
inline constexpr const char* kComfyUIModels = "/Linux/opt/ComfyUI/models";
inline constexpr const char* kComfyUIInput = "/Linux/opt/ComfyUI/input";
inline constexpr const char* kComfyUIOutput = "/Linux/opt/ComfyUI/output";
inline constexpr const char* kComfyUIWorkflows = "/Desktop/Documents/ComfyUI";

// The Maps application (src/Maps; the "Maps" application's folder): the downloaded maps, each a PMTiles file with a .json beside it that says what it is, the
// list of what can be downloaded, and where the map was when the window was last closed.
inline constexpr const char* kMapsFolder = "/AppStore/Maps";
inline constexpr const char* kMapsCatalog = "/AppStore/Maps/catalog.json";
inline constexpr const char* kMapsSettings = "/AppStore/Maps/settings.json";

// The Knowledge Base (src/Knowledge, desktop::KnowledgeWindow; the "KnowledgeBase" application's folder): the downloaded libraries, each a ZIM archive (in
// parts where the disk cannot hold it in one file) with a .json beside it that says what it is, the lists of what can be downloaded, the settings with the
// bookmarks, and the documents from archives that were handed to another application.
inline constexpr const char* kKnowledgeFolder = "/AppStore/KnowledgeBase";
inline constexpr const char* kKnowledgeCollections = "/AppStore/KnowledgeBase/collections.json";
inline constexpr const char* kKnowledgeWikipedias = "/AppStore/KnowledgeBase/wikipedia.json";
inline constexpr const char* kKnowledgeLabels = "/AppStore/KnowledgeBase/drug-labels.json";      // (which drug labels openFDA has)
inline constexpr const char* kKnowledgeSettings = "/AppStore/KnowledgeBase/settings.json";
inline constexpr const char* kKnowledgeSettingsNew = "/AppStore/KnowledgeBase/settings.json.new";      // (written first, then put in its place)
inline constexpr const char* kKnowledgeOpened = "/AppStore/KnowledgeBase/Opened";

// Education (src/Education, desktop::EducationWindow; the "Education" application's folder): courses from Kolibri's library. Content has them laid out the way
// Kolibri does, so that its drives and folders can be read and made with it: databases/<channel>.sqlite3 are the tables of contents, storage/a/b/ab....mp4 the files,
// named by their MD5. Beside it are the list of what can be downloaded, which files are here and were checked, what is still to be fetched, the settings, and
// a file for every learner with what was learned.
inline constexpr const char* kEducationFolder = "/AppStore/Education";
inline constexpr const char* kEducationDatabases = "/AppStore/Education/content/databases";
inline constexpr const char* kEducationStorage = "/AppStore/Education/content/storage";
inline constexpr const char* kEducationDownloads = "/AppStore/Education/Downloads";      // what has not arrived whole yet
inline constexpr const char* kEducationChannels = "/AppStore/Education/channels.json";
inline constexpr const char* kEducationFiles = "/AppStore/Education/files.list";
inline constexpr const char* kEducationQueue = "/AppStore/Education/queue.json";
inline constexpr const char* kEducationSettings = "/AppStore/Education/settings.json";
inline constexpr const char* kEducationClasses = "/AppStore/Education/classes.json";      // classes, and the lessons and quizzes of their teachers
inline constexpr const char* kEducationLearners = "/AppStore/Education/Learners";

// The Bible program (src/Bible, desktop::BibleReader; the "Bible" application's folder): the e-Sword modules that were added to it, its settings, and
// the study notes, which are an e-Sword commentary of their own.
inline constexpr const char* kBibleFolder = "/AppStore/Bible";
inline constexpr const char* kBibleModules = "/AppStore/Bible/Modules";
inline constexpr const char* kBibleSettings = "/AppStore/Bible/settings.txt";
inline constexpr const char* kBibleSettingsNew = "/AppStore/Bible/settings.txt.new";      // (written first, then put in its place)
inline constexpr const char* kBibleNotes = "/AppStore/Bible/Study Notes.cmtx";

// The name the EFI system partition is mounted under (the folder "/EFI").
inline constexpr const char* kEfiMountName = "EFI";

// What a Windows process sees as C:\Program Files, C:\Program Files (x86), C:\Users and C:\Windows.
inline constexpr const char* kWindowsProgramFiles = "/Windows/Program Files";
inline constexpr const char* kWindowsProgramFilesX86 = "/Windows/Program Files (x86)";
inline constexpr const char* kWindowsProgramData = "/Windows/ProgramData";
inline constexpr const char* kWindowsUsers = "/Windows/Users";
inline constexpr const char* kWindowsDirectory = "/Windows/Windows";
inline constexpr const char* kWindowsSystem32 = "/Windows/Windows/System32";
inline constexpr const char* kWindowsSysWow64 = "/Windows/Windows/SysWOW64";
// C:\Windows\WinSxS, the store of side-by-side assemblies (the OS's Microsoft.VC80.CRT and Microsoft.VC90.CRT, and whatever a redistributable installs):
// each is a manifest in kWindowsWinSxSManifests named
// <directory name>.manifest and its files in the folder <directory name> (arch_name_token_version_language_hash), where ntdll's activation contexts find them.
inline constexpr const char* kWindowsWinSxS = "/Windows/Windows/WinSxS";
inline constexpr const char* kWindowsWinSxSManifests = "/Windows/Windows/WinSxS/manifests";
// The registry of Windows programs (C:\Windows\System32\config, where Windows keeps its hives): the kernel keeps it in memory and writes the keys that
// are not volatile to kWindowsRegistryFile (src/Process/RegistryStore.hpp), first to kWindowsRegistryNewFile, which then takes the old file's place.
inline constexpr const char* kWindowsRegistryFolder = "/Windows/Windows/System32/config";
inline constexpr const char* kWindowsRegistryFile = "/Windows/Windows/System32/config/Registry.tcos";
inline constexpr const char* kWindowsRegistryNewFile = "/Windows/Windows/System32/config/Registry.tcos.new";
inline constexpr const char* kWindowsRegistryBadFile = "/Windows/Windows/System32/config/Registry.tcos.bad";      // a file found damaged at boot, kept aside
// Where installed Windows programs put their Start menu shortcuts (.lnk): for every user (C:\ProgramData\...) and, under each folder of
// kWindowsUsers, for one user (kWindowsUserStartMenuPrograms is relative to the user's folder). The desktop's Start menu lists them.
inline constexpr const char* kWindowsStartMenuPrograms = "/Windows/ProgramData/Microsoft/Windows/Start Menu/Programs";
inline constexpr const char* kWindowsUserStartMenuPrograms = "AppData/Roaming/Microsoft/Windows/Start Menu/Programs";

// What a Linux process sees as /bin, /etc, /home, /tmp and /usr/bin.
inline constexpr const char* kLinuxBin = "/Linux/bin";
inline constexpr const char* kLinuxEtc = "/Linux/etc";
inline constexpr const char* kLinuxHome = "/Linux/home";
inline constexpr const char* kLinuxTmp = "/Linux/tmp";
inline constexpr const char* kLinuxUsrBin = "/Linux/usr/bin";
inline constexpr const char* kLinuxRootHome = "/Linux/root";   // root's home folder (Linux programs run as root)
// Where installed Linux programs put their desktop entries (.desktop files, the freedesktop.org menu): the desktop's Start menu lists them.
inline constexpr const char* kLinuxApplications = "/Linux/usr/share/applications";
inline constexpr const char* kLinuxLocalApplications = "/Linux/usr/local/share/applications";
inline constexpr const char* kLinuxRootApplications = "/Linux/root/.local/share/applications";
// Where a Linux process sees the Windows tree (/Windows, the C: drive), as under WSL: a path in the Linux process's own view, not one of the OS's file
// system. Files (and unix sockets, see Process/UnixSockets.hpp) made there by one kind of program are the other's.
inline constexpr const char* kLinuxWindowsDrive = "/mnt/c";
// Where a Linux process sees the user's files (/Desktop with Documents, Downloads, ...), the same way: what the desktop hands a Linux program (a file
// dropped on its window) is there for it to open.
inline constexpr const char* kLinuxDesktopDrive = "/mnt/desktop";
// Where a Windows process sees the user's files: C:\Users\Public\Desktop is /Desktop (a path in the Windows process's view of C:, as ProcessFiles has
// it, without the drive). The folder of that name in /Windows is hidden by it.
inline constexpr const char* kWindowsDesktopFolder = "/Users/Public/Desktop";
// The X server's sockets (src/X11/X11SocketServer.hpp): /tmp/.X11-unix/X<display> as Linux programs see it, and where that is on the system's file system.
inline constexpr const char* kLinuxX11SocketFolder = "/tmp/.X11-unix";
inline constexpr const char* kX11SocketFolder = "/Linux/tmp/.X11-unix";
// The runtime folder of the Linux programs' user ($XDG_RUNTIME_DIR, root's: there are no other users yet) as they see it and where it is on the
// system's file system. The Wayland compositor's socket is there (src/Wayland/WaylandSocketServer.hpp: WAYLAND_DISPLAY, wayland-0), and the
// kernel's PipeWire listens there (src/PipeWire/SocketServer.hpp): pipewire-0 (PipeWire's protocol) and pulse/native (PulseAudio's).
inline constexpr const char* kLinuxRuntimeFolder = "/run/user/0";
inline constexpr const char* kLinuxRun = "/Linux/run";
inline constexpr const char* kLinuxRunUser = "/Linux/run/user";
inline constexpr const char* kRuntimeFolder = "/Linux/run/user/0";
inline constexpr const char* kWaylandDisplay = "wayland-0";
inline constexpr const char* kPipeWireSocket = "pipewire-0";
inline constexpr const char* kPulseSocket = "pulse/native";
// The kernel's D-Bus (src/DBus/SocketServer.hpp): the session bus is $XDG_RUNTIME_DIR/bus (DBUS_SESSION_BUS_ADDRESS), the system bus the standard
// /run/dbus/system_bus_socket (DBUS_SYSTEM_BUS_ADDRESS's default), as Linux programs see them; kSystemBusFolder is where that is on the system's disk.
inline constexpr const char* kSessionBusSocket = "bus";
// The SSH authentication agent's socket (src/Network/Ssh/Agent/SshAgentSocketServer.hpp) in the runtime folder: $SSH_AUTH_SOCK is
// /run/user/0/ssh-agent.socket in the Linux programs' environment (Process/ProgramEnvironment.cpp), the name OpenSSH's own user service uses.
inline constexpr const char* kSshAgentSocket = "ssh-agent.socket";
inline constexpr const char* kLinuxSystemBusSocket = "/run/dbus/system_bus_socket";
inline constexpr const char* kSystemBusFolder = "/Linux/run/dbus";
inline constexpr const char* kSystemBusSocket = "/Linux/run/dbus/system_bus_socket";
// Where the buses find the .service files of the programs they start on demand (dbus-daemon's standard folders; src/DBus/Activation.hpp).
inline constexpr const char* kSessionServicesFolder = "/Linux/usr/share/dbus-1/services";
inline constexpr const char* kSystemServicesFolder = "/Linux/usr/share/dbus-1/system-services";
inline constexpr const char* kLocalSessionServicesFolder = "/Linux/usr/local/share/dbus-1/services";
inline constexpr const char* kLocalSystemServicesFolder = "/Linux/usr/local/share/dbus-1/system-services";
// systemd unit folders, where D-Bus looks for a service's SystemdService= unit (there is no systemd: the bus runs the unit's ExecStart itself). The
// administrator's (/etc) come before the packages' (/usr/lib), as systemd reads them; the user folders are the session bus's.
inline constexpr const char* kLocalSystemUnitsFolder = "/Linux/etc/systemd/system";
inline constexpr const char* kSystemUnitsFolder = "/Linux/usr/lib/systemd/system";
inline constexpr const char* kLocalUserUnitsFolder = "/Linux/etc/systemd/user";
inline constexpr const char* kUserUnitsFolder = "/Linux/usr/lib/systemd/user";
// The machine's id (/etc/machine-id: 32 hex digits, made at the first start; D-Bus's Peer.GetMachineId, libdbus and sd-bus read it).
inline constexpr const char* kLinuxMachineId = "/Linux/etc/machine-id";
// Where device firmware is kept, as on Linux (/lib/firmware): the Intel NPU's is in intel/vpu, the AMD NPU's in amdnpu/<id>_<revision>.
// The files the system itself comes with are on the boot volume (the build's esp/firmware), laid out as in the repository's firmware folder: intel/vpu,
// amdnpu/<id>_<revision>, and the rest by name. Files in kFirmware, on the primary partition, come before them. See FileSystem/FirmwareFiles.hpp.
inline constexpr const char* kBootFirmware = "/EFI/firmware";
inline constexpr const char* kFirmware = "/firmware";
// A test on a real machine (scripts/hil-run.py, docs/HardwareTesting.md): the folder is on the boot volume only while one runs. The runner puts
// request.txt there (read through the firmware: src/HardwareTest/HardwareTestService.cpp), the kernel its log.
inline constexpr const char* kHardwareTestLog = "/EFI/hardware-test/log.txt";
inline constexpr const char* kLinuxFirmware = "/Linux/lib/firmware";
inline constexpr const char* kLinuxFirmwareIntelVpu = "/Linux/lib/firmware/intel/vpu";
inline constexpr const char* kLinuxFirmwareAmdNpu = "/Linux/lib/firmware/amdnpu";
inline constexpr const char* kBootFirmwareIntelVpu = "/EFI/firmware/intel/vpu";
inline constexpr const char* kBootFirmwareAmdNpu = "/EFI/firmware/amdnpu";

// The folders under /Windows (what C:\ holds on a Windows installation), parents before children.
inline constexpr const char* kWindowsFolders[] = {
    kWindowsProgramFiles,
    "/Windows/Program Files/Common Files",
    kWindowsProgramFilesX86,
    "/Windows/Program Files (x86)/Common Files",
    kWindowsProgramData,
    "/Windows/ProgramData/Microsoft",
    kWindowsUsers,
    "/Windows/Users/Default",
    "/Windows/Users/Public",
    "/Windows/Users/Public/Desktop",
    "/Windows/Users/Public/Documents",
    "/Windows/Users/Public/Downloads",
    "/Windows/Users/Public/Music",
    "/Windows/Users/Public/Pictures",
    "/Windows/Users/Public/Videos",
    kWindowsDirectory,
    "/Windows/Windows/Fonts",
    "/Windows/Windows/Logs",
    kWindowsSystem32,
    "/Windows/Windows/System32/drivers",
    "/Windows/Windows/System32/config",
    kWindowsSysWow64,
    "/Windows/Windows/Temp",
    kWindowsWinSxS,
    kWindowsWinSxSManifests,
};

// The folders under /Linux (the Filesystem Hierarchy Standard), parents before children. /dev, /proc and /sys are the places the kernel
// presents devices and process information; here they start out empty.
inline constexpr const char* kLinuxFolders[] = {
    kLinuxBin, "/Linux/boot", "/Linux/dev", kLinuxEtc, "/Linux/etc/opt", kLinuxHome, "/Linux/lib", kLinuxFirmware, "/Linux/lib/firmware/intel", kLinuxFirmwareIntelVpu, kLinuxFirmwareAmdNpu, "/Linux/lib64", "/Linux/media",
    "/Linux/mnt", "/Linux/opt", "/Linux/proc", "/Linux/root", "/Linux/run", kSystemBusFolder, "/Linux/run/user", kRuntimeFolder, "/Linux/run/user/0/pulse", "/Linux/sbin", "/Linux/srv", "/Linux/sys", kLinuxTmp,
    "/Linux/usr", kLinuxUsrBin, "/Linux/usr/include", "/Linux/usr/lib", "/Linux/usr/lib64", "/Linux/usr/local", "/Linux/usr/local/bin",
    "/Linux/usr/local/lib", "/Linux/usr/sbin", "/Linux/usr/share", "/Linux/usr/share/dbus-1", kSessionServicesFolder, kSystemServicesFolder, "/Linux/var", "/Linux/var/cache", "/Linux/var/lib", "/Linux/var/log",
    "/Linux/var/tmp",
};

// Every folder of the layout that lives on the primary partition, parents before children. "/EFI" is not one: it is a mount.
inline constexpr const char* kFolders[] = {kDesktop, kDownloads, kDocuments, kPictures, kVideo, kAudio, kWindows, kLinux, kAppStore};

inline bool create_folder(filesystem::IFileSystem& fs, const char* folder) {
  const Status status = fs.create_directory(folder);
  return status == Status::Ok || status == Status::AlreadyExists;
}

// Creates the folders above (kFolders, then the Windows and Linux trees) in `fs` (the primary partition's own filesystem, or one standing in for it) when they are missing. Folders that
// exist stay as they are, and so does everything else in them. False if one could not be made (read-only medium, no space).
inline bool create_folders(filesystem::IFileSystem& fs) {
  bool ok = true;
  for (const char* folder : kFolders) ok &= create_folder(fs, folder);
  for (const char* folder : kWindowsFolders) ok &= create_folder(fs, folder);
  for (const char* folder : kLinuxFolders) ok &= create_folder(fs, folder);
  return ok;
}

// A system path as a Linux process names it, into *out: /Linux/x is /x, /Windows/x is /mnt/c/x, /Desktop/x is /mnt/desktop/x. False for a path a Linux
// process cannot see (/AppStore, /EFI, another volume) or on out-of-memory.
inline bool linux_view_of(StringView system_path, String* out) {
  struct Mount { const char* system; const char* seen; };
  const Mount mounts[] = {{kWindows, kLinuxWindowsDrive}, {kDesktop, kLinuxDesktopDrive}, {kLinux, ""}};
  for (const Mount& m : mounts) {
    const StringView root(m.system);
    if (system_path.size() < root.size() || system_path.first(root.size()) != root) continue;
    const StringView rest = system_path.without_prefix(root.size());
    if (!rest.empty() && rest[0] != '/') continue;      // ("/Linuxish" is not)
    if (!out->assign(StringView(m.seen)) || !out->append(rest)) [[unlikely]] return false;
    if (out->empty()) return out->push_back('/');
    return true;
  }
  return false;
}

// The other way: what a Linux process names /x (/mnt/c/x, /mnt/desktop/x) on the system. False for a relative path or on out-of-memory. (Windows'
// names are not folded to the case the files have: the caller opens them through the file system, which compares names as it does.)
inline bool system_path_of_linux(StringView linux_path, String* out) {
  if (linux_path.empty() || linux_path[0] != '/') return false;
  struct Mount { const char* seen; const char* system; };
  const Mount mounts[] = {{kLinuxWindowsDrive, kWindows}, {kLinuxDesktopDrive, kDesktop}};
  for (const Mount& m : mounts) {
    const StringView root(m.seen);
    if (linux_path.size() < root.size() || linux_path.first(root.size()) != root) continue;
    const StringView rest = linux_path.without_prefix(root.size());
    if (!rest.empty() && rest[0] != '/') continue;
    return out->assign(StringView(m.system)) && out->append(rest);
  }
  if (!out->assign(StringView(kLinux))) [[unlikely]] return false;
  return linux_path == StringView("/") || out->append(linux_path);
}

namespace detail {
inline bool same_letters(char a, char b) { return (a >= 'A' && a <= 'Z' ? char(a + 32) : a) == (b >= 'A' && b <= 'Z' ? char(b + 32) : b); }
}  // namespace detail

// A system path as a Windows process names it, into *out: /Windows/x is C:\x, /Desktop/x is C:\Users\Public\Desktop\x. False for a path a Windows
// process cannot see (/Linux, /AppStore, another volume, the hidden /Windows/Users/Public/Desktop) or on out-of-memory.
inline bool windows_view_of(StringView system_path, String* out) {
  struct Mount { const char* system; const char* seen; };
  const Mount mounts[] = {{kDesktop, kWindowsDesktopFolder}, {kWindows, ""}};
  for (const Mount& m : mounts) {
    const StringView root(m.system);
    if (system_path.size() < root.size() || system_path.first(root.size()) != root) continue;
    const StringView rest = system_path.without_prefix(root.size());
    if (!rest.empty() && rest[0] != '/') continue;
    if (m.seen[0] == 0) {      // under /Windows: not the folder the desktop's mount hides
      const StringView hidden(kWindowsDesktopFolder);
      if (rest.size() >= hidden.size()) {
        bool same = true;
        for (uint64_t i = 0; i < hidden.size() && same; ++i) same = detail::same_letters(rest[i], hidden[i]);
        if (same && (rest.size() == hidden.size() || rest[hidden.size()] == '/')) return false;
      }
    }
    if (!out->assign(StringView("C:"))) [[unlikely]] return false;
    for (char c : StringView(m.seen)) if (!out->push_back(c == '/' ? '\\' : c)) [[unlikely]] return false;
    for (char c : rest) if (!out->push_back(c == '/' ? '\\' : c)) [[unlikely]] return false;
    if (out->size() == 2) return out->push_back('\\');
    return true;
  }
  return false;
}

// The other way: what a Windows process names C:\x (or C:/x) on the system. False for another drive, a relative path or on out-of-memory. (Names keep
// the case they are written in, as for system_path_of_linux.)
inline bool system_path_of_windows(StringView windows_path, String* out) {
  if (windows_path.size() < 3 || !detail::same_letters(windows_path[0], 'c') || windows_path[1] != ':' || (windows_path[2] != '\\' && windows_path[2] != '/'))
    return false;
  String rest(out->allocator());
  for (char c : windows_path.without_prefix(2)) if (!rest.push_back(c == '\\' ? '/' : c)) [[unlikely]] return false;
  StringView r = rest.view();
  while (r.size() > 1 && r[r.size() - 1] == '/') r = r.first(r.size() - 1);
  const StringView hidden(kWindowsDesktopFolder);
  bool desktop = r.size() >= hidden.size() && (r.size() == hidden.size() || r[hidden.size()] == '/');
  for (uint64_t i = 0; desktop && i < hidden.size(); ++i) desktop = detail::same_letters(r[i], hidden[i]);
  if (desktop) return out->assign(StringView(kDesktop)) && out->append(r.without_prefix(hidden.size()));
  if (!out->assign(StringView(kWindows))) [[unlikely]] return false;
  return r == StringView("/") || out->append(r);
}

// "/AppStore/<app>" or "/AppStore/<app>/<sub>" in *path (replacing what it held). `app` is one folder name ("Browser"); `sub` may be a
// path ("Cache", "Cache/images") or empty. False if `app` is not a valid folder name, or on out-of-memory.
inline bool app_store_path(String* path, StringView app, StringView sub = StringView()) {
  if (!filesystem::valid_name(app)) return false;
  if (!path->assign(kAppStore) || !path->push_back('/') || !path->append(app)) [[unlikely]] return false;
  if (sub.empty()) return true;
  return path->push_back('/') && path->append(sub);
}

// Creates the folder "/AppStore/<app>" (and "/AppStore" itself if it is missing) in `fs`. Call once when an application first needs to
// store something; an existing folder is fine.
inline Status create_app_folder(filesystem::IFileSystem& fs, StringView app, allocators::IAllocator& allocator) {
  String path(allocator);
  if (!app_store_path(&path, app)) [[unlikely]] return Status::InvalidPath;
  const Status parent = fs.create_directory(kAppStore);
  if (parent != Status::Ok && parent != Status::AlreadyExists) return parent;
  const Status status = fs.create_directory(path.view());
  return status == Status::AlreadyExists ? Status::Ok : status;
}

}  // namespace filesystem::layout
