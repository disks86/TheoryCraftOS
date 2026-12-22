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

#ifdef TCOS_KNOWLEDGE_SELFTEST
#include "Knowledge/LabelDownload.hpp"
#include "Media/Zip.hpp"
#endif
#include "Process/WindowsSystem.hpp"
#include "Proofing/ProofingService.hpp"
#include "Process/WindowsRegistry.hpp"
#include "Process/Win32k/Win32k.hpp"
#include "Process/Win32k/Win32kUserMisc.hpp"
#include "Process/Win32k/Win32kDesktopBridge.hpp"
#include "X11/X11SocketServer.hpp"
#include "Wayland/Dxg/WaylandDxgImage.hpp"
#include "Wayland/Media/WaylandClipboardPng.hpp"
#include "Wayland/WaylandSocketServer.hpp"
#include "DBus/Bus.hpp"
#include "DBus/MachineId.hpp"
#include "DBus/Notifications.hpp"
#include "DBus/ProgramActivator.hpp"
#include "DBus/SocketServer.hpp"
#include "PipeWire/Graph.hpp"
#include "PipeWire/CameraSource.hpp"
#include "PipeWire/ScreenSource.hpp"
#include "PipeWire/DxgGpuImages.hpp"
#include "PipeWire/VideoWatcher.hpp"
#include "PipeWire/NativeServer.hpp"
#include "PipeWire/PulseServer.hpp"
#include "PipeWire/KernelPipeFiles.hpp"
#include "PipeWire/StackRtpNetwork.hpp"
#include "PipeWire/SocketServer.hpp"
#include "PipeWire/WindowsAudioService.hpp"
#include "Process/WindowsFonts.hpp"
#include "Font/SystemFontService.hpp"
#include "OpenGl/WindowsGl.hpp"
#include "Jit/CodePageSource.hpp"
#include "Jit/CrossCoreTlbShootdown.hpp"
#include "Jit/KernelCodeMemory.hpp"
#include "Jit/JitSelfTest.hpp"
#include "Jit/KernelJit.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Firmware.hpp"
#include "Allocators/Allocator.hpp"
#include "Hardware/Bus/Pci/PciBar.hpp"
#include "Hardware/MmioMapper.hpp"
#include "Graphics/VirtGpu/VirtioVirtGpuHost.hpp"
#include "Process/WindowsVirtGpu.hpp"
#include "Process/LinuxProcess.hpp"
#include "Process/LinuxRenderNode.hpp"
#include "Process/UserPageTables.hpp"
#include "Hardware/MidiDevice/X86MidiPortIo.hpp"
#include "Hardware/MidiDevice/Usb/UsbMidiService.hpp"
#include "Hardware/GameController/GameControllerService.hpp"
#include "Hardware/VirtualReality/VrDeviceService.hpp"
#include "Hardware/GameController/WindowsGamepadService.hpp"
#include "Hardware/GameController/Usb/XboxWirelessAdapter.hpp"
#include "Hardware/LinuxGamepads.hpp"
#include "Kernel/Paging.hpp"
#include "CPUScheduler/Scheduler.hpp"
#include "console.hpp"
#ifdef TCOS_BROWSER_SELFTEST
#include "Desktop/BrowserSelfTest.hpp"
#endif
#include "Hardware/Bus/SystemPciBus.hpp"
#include "Hardware/Acpi/AcpiTables.hpp"
#include "Hardware/Bus/Usb/UsbBus.hpp"
#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"
#include "Hardware/Iommu/DmaProtection.hpp"
#include "Hardware/SecurityKey/UsbSecurityKey.hpp"
#include "SmartCard/SmartCardService.hpp"
#include "Hardware/Printer/SystemPrinters.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuPool.hpp"
#include "Hardware/Driver/AcpiPlatformBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/KernelInterruptLines.hpp"
#include "Hardware/Driver/KernelTimeSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuFunctionPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/Acpi/GpuAcpiPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/AppleGmux.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuMuxSwitch.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/PcieLink.hpp"
#include "Hardware/GraphicsProcessingUnit/SystemGpu.hpp"
#include "Hardware/Monitor/Edid.hpp"
#include "Hardware/Monitor/MonitorDisplay.hpp"
#include "Graphics/Graphics2D/ScaledRenderer2D.hpp"
#include "Graphics/Graphics2D/CellTextFace.hpp"
#include "Hardware/Monitor/MonitorRenderers.hpp"
#include "Hardware/Monitor/SystemMonitors.hpp"
#include "SystemInventory.hpp"
#include "SystemNetworkDetails.hpp"
#include "SystemWirelessDetails.hpp"
#include "SystemBluetoothDetails.hpp"
#include "BootLog.hpp"
#include "WebGl/AccelConformance.hpp"
#include "Graphics/Logo/Logo.hpp"
#include "Utility/AllocatedView.hpp"
#include "Document/Xps/XpsEasyPrint.hpp"
#include "Desktop/AppMan/HttpNetwork.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "Network/Vpn/EndpointInfo.hpp"
#include "Network/Vpn/VpnService.hpp"
#include "Process/ProgramEnvironment.hpp"
#include "Utility/ByteText.hpp"
#include "Desktop/AppMan/KernelSetupHost.hpp"
#include "Desktop/Desktop.hpp"
#ifdef TCOS_VIDEO_EDITOR_SELFTEST
#include "Media/AudioCodecs.hpp"
#include "Media/Mp4.hpp"
#include "Media/VideoFiles.hpp"
#include "VideoEditor/Export.hpp"
#endif
#include "Graphics/Graphics3D/DxgAccelerator.hpp"
#include "Graphics/GraphicsPool.hpp"
#include "Graphics/SystemDxg.hpp"
#include "Process/Win32k/Win32kWindowPictures.hpp"
#include "Graphics/Graphics3D/Venus/VenusDevice.hpp"
#include "Kernel/Dxgkrnl/Adapter.hpp"
#include "Kernel/Dxgkrnl/Conformance.hpp"
#include "Graphics/SystemGraphics.hpp"
#include "WebGl/Accelerator.hpp"
#include "WebGl/KernelClient.hpp"
#include "Hardware/ImageSignalProcessor/SystemImageSignalProcessor.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuFirmwareFile.hpp"
#include "Hardware/NeuralProcessingUnit/SystemNeuralProcessingUnit.hpp"
#include "Hardware/NetworkInterface/SystemNetworkInterfaces.hpp"
#include "Hardware/Bus/Rtsx/RtsxDriver.hpp"
#include "Hardware/StorageDevice/Sd/SdStorageDevice.hpp"
#include "Hardware/StorageDevice/SystemStorageDevices.hpp"
#include "Hardware/SystemHardware.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Network/Tcp/TcpManager.hpp"
#include "Process/Sockets.hpp"
#include "Network/Ftp/FtpFileSystem.hpp"
#include "Network/NetworkVolume.hpp"
#include "Network/Nfs/NfsVolume.hpp"
#include "Network/Proxy/ProxyConnector.hpp"
#include "Network/Sftp/SftpFileSystem.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/PortMapping/PortMapper.hpp"
#include "Network/Ssh/Agent/SshAgentSocketServer.hpp"
#include "Network/Ssh/SshAgent.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "Network/Smb/SmbVolume.hpp"
#include "Crypto/Random.hpp"
#include "Kernel/Thread.hpp"
#if defined(__x86_64__)
#include "Kernel/UserMode.hpp"
#endif
#include "Audio/AudioCaptureHub.hpp"
#include "Audio/AudioMixer.hpp"
#include "Audio/AudioRouter.hpp"
#include "Hardware/AudioDevice/SystemAudioDevices.hpp"
#include "Hardware/Camera/SystemCameras.hpp"
#include "Hardware/ParallelPort/KernelParallelPortTiming.hpp"
#include "Hardware/ParallelPort/SystemParallelPorts.hpp"
#include "Hardware/SerialPort/SystemSerialPorts.hpp"
#include "Hardware/SerialPort/Usb/UsbSerialPorts.hpp"
#include "Hardware/Firmware/Smbios.hpp"
#include "Hardware/Platform/Framework/FrameworkPlatform.hpp"
#include "Hardware/Platform/Valve/ValvePlatform.hpp"
#include "Hardware/SerialPort/X86SerialPortIo.hpp"
#include "Hardware/Clock/TscClock.hpp"
#include "Hardware/Platform/AMD/AmdRyzenPlatform.hpp"
#include "Hardware/Chipset/SystemChipset.hpp"
#include "Hardware/VideoCodec/SystemVideoCodecs.hpp"
#ifdef TCOS_AMD_VEGAM
#include "Hardware/GraphicsProcessingUnit/AMD/AmdVegaM.hpp"
#include "Hardware/VideoCodec/AMD/AmdGmc8Memory.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdVbios.hpp"
#include "Hardware/Acpi/AcpiTables.hpp"
#include "Kernel/Apic.hpp"
#include "Kernel/Interrupts.hpp"
#endif
#include "Media/CabinetService.hpp"
#include "Media/MediaCodecs.hpp"
#include "Hardware/Guest/QemuTestExit.hpp"
#include "HardwareTest/HardwareTestService.hpp"
#include "Hardware/StorageDevice/BootPartition.hpp"
#include "Install/EfiBootOption.hpp"
#include "Hardware/Guest/SystemGuestServices.hpp"
#include "Hardware/HyperV/SystemHyperV.hpp"
#include "Hardware/VMware/VmwareTools.hpp"
#include "Hardware/SystemInput.hpp"
#include "Hardware/Mouse/I2c/PlatformI2cHid.hpp"
#include "Hardware/Power/PowerManager.hpp"
#include "Hardware/Tpm/TpmDriver.hpp"
#include "Hardware/Power/Thermal.hpp"
#include "Hardware/Bus/Ish/IshDriver.hpp"
#include "Hardware/Sensor/AmdSfh/AmdSfhDriver.hpp"
#include "Hardware/Pen/PenMouse.hpp"
#include "Hardware/Sensor/AcpiAmbientLight.hpp"
#include "Hardware/HardwareMonitor/SystemHardwareMonitor.hpp"
#include "Hardware/Platform/Valve/SteamDeckAcpi.hpp"
#include "Hardware/Sensor/SensorHub.hpp"
#ifdef TCOS_BLUETOOTH
#include "Hardware/Bluetooth/BluetoothService.hpp"
#include "Hardware/Bluetooth/HidOverGatt.hpp"
#include "Hardware/Bluetooth/HidpHost.hpp"
#include "Hardware/WirelessInterface/Intel/IwlDriver.hpp"      // (FileSystemFirmwareSource reads /firmware)
#endif
#include "Hardware/WirelessInterface/WifiAdapterProbe.hpp"   // (and WifiFirmwareSource.hpp: FileSystemFirmwareSource)
#ifdef TCOS_AMD_NPU
#include "Hardware/NeuralProcessingUnit/NpuFirmwareFile.hpp"
#endif
#ifdef TCOS_INTEL_NPU
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Kernel/Apic.hpp"
#endif
#ifdef TCOS_INTEL_WIFI
#include "Hardware/WirelessInterface/Intel/IwlWireless.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Kernel/Apic.hpp"
#include "Kernel/Interrupts.hpp"
#endif
#ifdef TCOS_THUNDERBOLT
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Bus/Pci/PciMsix.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltDriver.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltNet.hpp"
#include "Hardware/Bus/Thunderbolt/ThunderboltStartup.hpp"
#include "Hardware/Bus/Thunderbolt/Usb4Policy.hpp"
#include "Hardware/Bus/Thunderbolt/Usb4PolicyGroup.hpp"
#include "Desktop/ThunderboltPrompts.hpp"
#include "Kernel/Apic.hpp"
#include "Kernel/Interrupts.hpp"
#endif
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Program/AppRunScript.hpp"
#include "Program/EmulatedTask.hpp"
#include "Program/ProgramRunner.hpp"
#include "SystemFileSystem.hpp"
#include "SystemInstall.hpp"
#include "Browser/HttpPageLoader.hpp"
#include "Browser/WebRandom.hpp"
#include "Network/Tls/CaBundle.hpp"
#include "Database/SystemDatabases.hpp"
#include "Database/Local/SystemSettings.hpp"
#include "Kernel/Numa.hpp"
#include "Hardware/Acpi/SystemAcpiHost.hpp"
#include "Hardware/Acpi/SystemAcpiPorts.hpp"
#include "Hardware/Acpi/AcpiEvents.hpp"
#include "Hardware/Platform/Laptop/LaptopChargeLimit.hpp"
#include "Hardware/Platform/Laptop/LaptopHotkeys.hpp"
#include "Hardware/UsbTypeC/AcpiUcsiTransport.hpp"
#include "Hardware/UsbTypeC/KernelUcsiClock.hpp"
#include "Hardware/UsbTypeC/UsbTypeCSystem.hpp"
#include "Hardware/Backlight/AcpiBacklight.hpp"
#include "Hardware/Backlight/AcpiVideoKeys.hpp"
#include "Hardware/Backlight/IntelPchBacklight.hpp"
#include "Hardware/Acpi/IoApic.hpp"
#include "Hardware/Battery/AcpiBattery.hpp"
#include "Hardware/EmbeddedController/ChromeEc/SettingsChargeLimitStore.hpp"
#include "Hardware/EmbeddedController/ChromeEc/SystemChromeEc.hpp"
#include "SystemMonitor.hpp"
#include "SystemBattery.hpp"
#include "Hardware/Battery/ChargeLimitControls.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Desktop/Format.hpp"
#include "Maps/HttpMapNetwork.hpp"
#include "SystemAssistant.hpp"
#include "SystemPrintService.hpp"
#include "uefi.hpp"

// TCOS_SELFTESTS (cmake -DTCOS_SELFTESTS=ON) adds the boot-time self-checks and demos of every
// subsystem; the default boot only reports the hardware and opens the desktop.
#include "GraphicsDemo.hpp"
#ifdef TCOS_SELFTESTS
#include "AsyncDemo.hpp"
#include "AudioDemo.hpp"
#include "ConcurrentDemo.hpp"
#include "ContainerDemo.hpp"
#include "FileSystemDemo.hpp"
#include "GuiDemo.hpp"
#include "IspDemo.hpp"
#include "KernelDemo.hpp"
#include "NetworkDemo.hpp"
#include "NetworkStackDemo.hpp"
#include "StorageDemo.hpp"
#include "ThreadSafetyDemo.hpp"
#include "UtilityDemo.hpp"
#endif
#include "NpuDemo.hpp"   // (also outside the demos: the NPU benchmark of a hardware test)
#if defined(TCOS_USERMODE_DEMO) || defined(TCOS_WINE_TEST_PROGRAM)
#include "UserModeDemo.hpp"
#endif

// gdb: `set var g_debugger_attached = 1` releases the boot-time spin loop.
extern "C" {
volatile int g_debugger_attached = 0;
// Exported so gdb/scripts can locate the image without symbols.
uint64_t g_image_base = 0;
uint64_t g_image_size = 0;      // (its size in memory, and from its PE header the preferred base, the checksum and the link time: SystemModuleInformation lists the kernel's image)
uint64_t g_image_default_base = 0;
uint32_t g_image_checksum = 0, g_image_timestamp = 0;
}

#ifdef TCOS_SELFTESTS
// Scheduler demo. Tasks may run on other cores, where firmware (and so the
// console) is off limits, so they only touch memory; the boot core reports.
struct DemoState {
  hardware::ICentralProcessingUnit* cpu;
  uint32_t done;
  uint64_t cores_used;  // bit n set => core n ran a task
};

static void demo_task(void* context) {
  auto* state = static_cast<DemoState*>(context);
  for (volatile int i = 0; i < 2000000; i = i + 1) {}  // long enough for tasks to overlap
  __atomic_fetch_or(&state->cores_used, 1ull << state->cpu->current_core(), __ATOMIC_SEQ_CST);
  __atomic_fetch_add(&state->done, 1, __ATOMIC_SEQ_CST);
}
#endif

using bootlog::Entry;
using bootlog::Level;

#if defined(TCOS_INTEL_WIFI) || defined(TCOS_INTEL_NPU) || defined(TCOS_AMD_VEGAM)
// A device's interrupt handler through the scheduler's device table (kernel::set_device_interrupt_handler): the interrupt is counted against the
// device and what the handler wakes is placed near this core. Returns the device's id (-1 if the table is full: the handler is set all the same).
static int32_t attach_device_interrupt(kernel::Vector vector, const char* name, kernel::InterruptHandler handler, void* context) {
  const int32_t device = kernel::register_io_device(name, static_cast<int32_t>(kernel::current_core()));
  if (!kernel::set_device_interrupt_handler(vector, device, handler, context)) kernel::set_interrupt_handler(vector, handler, context);
  return device;
}
static void detach_device_interrupt(kernel::Vector vector, int32_t* device) {
  kernel::set_device_interrupt_handler(vector, *device, nullptr, nullptr);   // (clears the vector either way)
  kernel::unregister_io_device(*device);
  *device = -1;
}
#endif

#ifdef TCOS_INTEL_WIFI
// The Wi-Fi card's MSI: the transport masks the card and says an interrupt came; the interface looks at the card on its next call.
static kernel::Frame* on_wifi_interrupt(kernel::Frame* frame, void* radio) {
  kernel::apic::eoi();
  static_cast<hardware::IwlWirelessInterface*>(radio)->on_interrupt();
  return frame;
}
#endif

#ifdef TCOS_INTEL_NPU
// The Intel NPU's MSI: counts the interrupts and touches nothing else (the device is not thread safe); the desktop loop then has the executor look at the NPU.
static uint32_t g_intel_npu_interrupts = 0;
static kernel::Frame* on_intel_npu_interrupt(kernel::Frame* frame, void*) {
  kernel::apic::eoi();
  __atomic_fetch_add(&g_intel_npu_interrupts, 1, __ATOMIC_ACQ_REL);
  return frame;
}
#endif

#ifdef TCOS_THUNDERBOLT
// The desktop's PCIe questions answered through the USB4 connection policies (one per controller).
struct Usb4Approvals final : desktop::IThunderboltApprovals {
  hardware::Usb4PolicyGroup policies;
  bool next_request(Request* out) override {
    hardware::Usb4DeviceInfo info;
    if (!policies.next_request(&info)) return false;
    out->id = info.uid;
    __builtin_memcpy(out->vendor, info.vendor, sizeof out->vendor);
    __builtin_memcpy(out->name, info.name, sizeof out->name);
    return true;
  }
  void approve(uint64_t id, bool always) override { policies.approve(id, always); }
  void deny(uint64_t id) override { policies.deny(id); }
};

// Moves the Thunderbolt interrupt (MSI-X or MSI, whichever is on) to another core, when the scheduler finds its work runs there (kernel::set_io_device_retarget).
struct ThunderboltInterruptRoute {
  UniquePointer<hardware::PciMsix>* msix = nullptr;
  UniquePointer<hardware::PciMsi>* msi = nullptr;
};
static bool retarget_thunderbolt_interrupt(void* context, uint32_t, uint64_t hardware_id) {
  ThunderboltInterruptRoute* route = static_cast<ThunderboltInterruptRoute*>(context);
  if (hardware_id > 0xFF) return false;
  if (*route->msix) return (*route->msix)->retarget(static_cast<uint32_t>(hardware_id));
  if (*route->msi) return (*route->msi)->retarget(0xFEE00000u | (hardware_id << 12));
  return false;
}

// The Thunderbolt host interface's MSI: the driver reads the chip's notify registers (which lets it interrupt again) and counts; the desktop loop then reads the control channel.
static kernel::Frame* on_thunderbolt_interrupt(kernel::Frame* frame, void* driver) {
  kernel::apic::eoi();
  static_cast<hardware::ThunderboltDriver*>(driver)->on_interrupt();
  return frame;
}
#endif

#ifdef TCOS_ACPI_EVENTS
// What the buttons of the laptop did, counted where the events are polled and acted on in the desktop loop.
struct AcpiButtonSink final : hardware::IAcpiButtonListener {
  uint32_t power = 0, sleep = 0, lid_closed = 0, lid_opened = 0;
  void on_button(hardware::AcpiButton button, bool lid_open) override {
    if (button == hardware::AcpiButton::Power) ++power;
    else if (button == hardware::AcpiButton::Sleep) ++sleep;
    else if (lid_open) ++lid_opened;
    else ++lid_closed;
  }
};

// The system control interrupt: the handler masks the I/O APIC input (it is level triggered: it stays up until the event registers are cleared) and says so; the loop reads the events and unmasks.
struct AcpiSciState {
  hardware::IoApic* ioapic = nullptr;
  uint32_t gsi = 0;
  uint32_t pending = 0, arrived = 0;
};
static kernel::Frame* on_acpi_sci(kernel::Frame* frame, void* context) {
  kernel::apic::eoi();
  AcpiSciState* sci = static_cast<AcpiSciState*>(context);
  sci->ioapic->mask(sci->gsi, true);
  __atomic_fetch_add(&sci->arrived, 1, __ATOMIC_ACQ_REL);
  __atomic_store_n(&sci->pending, 1, __ATOMIC_RELEASE);
  return frame;
}
#endif

#ifdef TCOS_THUNDERBOLT
constexpr uint32_t kMostThunderboltControllers = kernel::kVectorThunderboltCount / 2;

// The firmware says Notify(device, 2) when a controller (or a root port above it) woke the machine: counted, for the desktop loop to act on.
struct ThunderboltWakeListener final : hardware::IAcpiNotifyListener {
  struct Source {
    acpi::Node* controller = nullptr;
    uint32_t wakes = 0;
  };
  hardware::AcpiEvents* events = nullptr;
  Source sources[kMostThunderboltControllers];
  void on_notify(acpi::Node* device, uint32_t value) override {
    if (value != 2 || !events) return;
    for (Source& source : sources)
      if (source.controller && events->is_within(device, source.controller)) ++source.wakes;
  }
};

// One Thunderbolt / USB4 host interface and what belongs to it (a machine may have several: AMD's have one per port). Until `startup` has ended nothing else touches the driver.
struct ThunderboltController {
  ThunderboltController() = default;
  ThunderboltController(const ThunderboltController&) = delete;
  ThunderboltController& operator=(const ThunderboltController&) = delete;

  hardware::PciAddress address = {0, 0, 0};
  UniquePointer<hardware::ThunderboltDriver> driver;
  UniquePointer<hardware::ThunderboltStartup> startup;
  UniquePointer<hardware::FileTbKeyStore> keys;       // the keys of devices approved at the secure level
  UniquePointer<hardware::ThunderboltNet> net;        // networking to another host on the cable (after the driver: it goes first)
  hardware::ThunderboltNetLink* link = nullptr;       // its entry in the list of network interfaces, which outlives them both
  // USB4 hosts (the software connection manager): USB 3 and DisplayPort tunnels for every device, PCIe only for those the user allows
  // (asked on the desktop, "always" kept in /AppStore/Thunderbolt/Approved).
  UniquePointer<hardware::FileUsb4ApprovalStore> approved;
  UniquePointer<hardware::Usb4Policy> policy;
  uint64_t devices = 0;
  UniquePointer<hardware::PciMsix> msix;              // its MSI-X, when the machine delivers it
  UniquePointer<hardware::PciMsi> msi;                // else its MSI
  bool msi_working = false;                           // an interrupt arrived in the start-up check: the loop reads the channel only when one comes
  uint8_t vector = 0;                                 // the control channel's; the next one is the data rings'
  int32_t io_device = -1;                             // its entry in the scheduler's device table (kernel::register_io_device)
  ThunderboltInterruptRoute route{&msix, &msi};
  ThunderboltWakeListener::Source* wake = nullptr;    // where the firmware's wake notifications are counted
  uint32_t wakes_seen = 0, interrupts_seen = 0, idle = 0;
  bool asleep = false;                                // in D3hot: its registers are not read
  uint64_t idle_since = 0;
};

// "Thunderbolt: PCI 0xc6:0x0.5: ..." - which of the controllers a line of the log is about.
static Entry& thunderbolt_entry(Entry& e, const ThunderboltController& tb) {
  return e.text("PCI ").hex(tb.address.bus).text(":").hex(tb.address.device).text(".").dec(tb.address.function).text(": ");
}
#endif

#ifdef TCOS_AMD_VEGAM
// The Radeon RX Vega M's MSI: counts the interrupts; the desktop loop then reads the card's interrupt ring (no register is touched here).
static uint32_t g_vega_interrupts = 0;
static kernel::Frame* on_vega_interrupt(kernel::Frame* frame, void*) {
  kernel::apic::eoi();
  __atomic_fetch_add(&g_vega_interrupts, 1, __ATOMIC_ACQ_REL);
  return frame;
}

// What is on a connector, from its monitor's EDID over the DDC lines: "DELL U2720Q 2560x1440", the maker's name where the monitor gives none, or nothing. False if the connector
// cannot be read (no DDC line, DisplayPort) or nothing answered.
static bool describe_vega_monitor(hardware::AmdVegaM& card, const hardware::AtomConnectors::Connector& connector, allocators::IAllocator& allocator, FixedString<64>* text) {
  ByteBuffer raw(allocator);
  if (!card.read_edid(connector, &raw)) return false;
  hardware::EdidInfo info;
  if (!hardware::parse_edid(raw.view(), &info)) return false;
  text->assign("");
  if (info.name[0]) {
    text->append(StringView(info.name));
  } else {
    text->append(StringView(hardware::edid_vendor_name(info.manufacturer)));
  }
  hardware::EdidTiming best;
  if (info.best_timing(&best) && best.width && best.height) {
    text->append(StringView(" "));
    text->append_uint(best.width);
    text->append(StringView("x"));
    text->append_uint(best.height);
  }
  return true;
}
#endif

// Waits up to `microseconds` for a key press (any keyboard we have, else the firmware's input).
// The logo at the top left of the boot screen, the log below it. Skipped quietly if it cannot be decoded or there is no memory for it.
static void show_boot_logo(allocators::IAllocator& allocator) {
  constexpr uint32_t kSize = 128, kBackground = 0x101018;   // (the console's own background)
  graphics::Logo logo(allocator);
  ArrayView<uint32_t> pixels = allocate_view<uint32_t>(allocator, uint64_t{kSize} * kSize);
  if (!pixels.empty() && logo.load(graphics::embedded_logo_png()) && logo.render(kSize, kBackground, pixels))
    console::show_banner(ArrayView<const uint32_t>(pixels.data(), pixels.size()), kSize, kSize);
  release_view(allocator, pixels);
}

static void wait_for_key(efi::SystemTable* st, hardware::SystemInput& input, uint64_t microseconds) {
  const uint64_t start = hardware::uptime_us();
  while (hardware::uptime_us() - start < microseconds) {
    hardware::KeyEvent key;
    if (input.keyboards().count() > 0) {
      if (input.keyboard().poll(&key) && key.pressed) return;
    } else {
      efi::InputKey firmware_key;
      if (st->con_in && st->con_in->read_key_stroke(st->con_in, &firmware_key) == efi::kSuccess) return;
    }
    hardware::delay_us(10000);
  }
}

// The taskbar clock: the firmware's real-time clock, whose fields are local time (QEMU: -rtc base=localtime).
// A USB mass-storage device was plugged in or pulled out: say so on the debug console and bring the file explorer up to date.
static void on_storage_change(void* context, StringView text) {
  console::debug_puts("Storage: ");
  console::debug_puts(text);
  console::debug_puts("\n");
  static_cast<desktop::Desktop*>(context)->refresh_explorers();
}

// File > Eject in the file explorer: safely remove the drive holding a volume. The answer is what the notice dialog says.
struct EjectContext {
  SystemFileSystem* files;
  FixedString<192> message;
};
static const char* on_eject(void* context, StringView volume, bool* succeeded) {
  auto* c = static_cast<EjectContext*>(context);
  c->message.assign(volume);
  const SystemFileSystem::EjectStatus status = c->files->eject(volume);
  *succeeded = status == SystemFileSystem::EjectStatus::Ok;
  switch (status) {
    case SystemFileSystem::EjectStatus::Ok: c->message.append(" can be removed safely"); break;
    case SystemFileSystem::EjectStatus::InUse: c->message.append(" is in use: close its files and folders first"); break;
    case SystemFileSystem::EjectStatus::NotEjectable: c->message.append(" cannot be ejected"); break;
    case SystemFileSystem::EjectStatus::NotFound: c->message.append(": no such drive"); break;
    case SystemFileSystem::EjectStatus::Failed: c->message.append(" could not be ejected: the drive did not take its data"); break;
  }
  return c->message.c_str();
}

// A USB keyboard or mouse was plugged in or pulled out: say so on the debug console, and show the pointer only while there is a mouse.
// VirtualBox asks for a window size: the nearest resolution the display can show that fits it.
struct VBoxDisplayContext {
  hardware::SystemMonitors* monitors;
  desktop::Desktop* desktop;
};
static void on_vbox_display_request(void* context, uint32_t width, uint32_t height) {
  auto* c = static_cast<VBoxDisplayContext*>(context);
  const hardware::MonitorSlot* primary = c->monitors->layout().primary();
  if (!primary) return;
  hardware::MonitorMode modes[32];
  const uint32_t count = c->monitors->compatible_resolutions(primary->id, modes, 32);
  const hardware::MonitorMode* best = nullptr;
  for (uint32_t i = 0; i < count; ++i) {
    if (modes[i].width > width || modes[i].height > height) continue;
    if (!best || uint64_t{modes[i].width} * modes[i].height > uint64_t{best->width} * best->height) best = &modes[i];
  }
  if (!best || (best->width == primary->physical_width && best->height == primary->physical_height)) return;
  if (c->monitors->set_resolution(primary->id, best->width, best->height)) c->desktop->apply_monitor_changes();
}

struct InputHotplugContext {
  hardware::SystemInput* input;
  desktop::Desktop* desktop;
};
static void on_input_change(void* context, StringView text) {
  auto* c = static_cast<InputHotplugContext*>(context);
  console::debug_puts("Input: ");
  console::debug_puts(text);
  console::debug_puts("\n");
  c->desktop->window().show_cursor(c->input->mice().count() > 0);
}

static bool read_local_time(void* context, desktop::DateTime* out) {
  auto* st = static_cast<efi::SystemTable*>(context);
  efi::Time t{};
  efi::Status status = efi::kSuccess;
  kernel::firmware([&] { status = st->runtime_services->get_time(&t, nullptr); });
  if (status != efi::kSuccess || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 || t.hour > 23 || t.minute > 59)
    return false;
  out->year = t.year;
  out->month = t.month;
  out->day = t.day;
  out->hour = t.hour;
  out->minute = t.minute;
  return true;
}

// The wall clock for the filesystems. The firmware clock can only be read here on the boot core, so it is read now and then and the time in
// between comes from the uptime counter: g_unix_us_at_boot is the (UTC) time of uptime 0 in microseconds, 0 while the clock is unknown.
static uint64_t g_unix_us_at_boot = 0;

static void sync_wall_clock(efi::SystemTable* st) {
  efi::Time t{};
  efi::Status status = efi::kSuccess;
  kernel::firmware([&] { status = st->runtime_services->get_time(&t, nullptr); });
  if (status != efi::kSuccess || t.year < 1970 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 || t.hour > 23 || t.minute > 59 || t.second > 59) return;
  int64_t seconds = filesystem::days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
  int32_t local_offset = 0;
  if (t.time_zone != efi::kUnspecifiedTimeZone && t.time_zone >= -1440 && t.time_zone <= 1440) {
    seconds += int64_t{t.time_zone} * 60;  // (UTC = local + zone)
    local_offset = -int32_t{t.time_zone} * 60;
  }
  filesystem::set_local_offset_seconds(local_offset);
  if (seconds <= 0) return;
  __atomic_store_n(&g_unix_us_at_boot, static_cast<uint64_t>(seconds) * 1000000ull - hardware::uptime_us(), __ATOMIC_RELAXED);
}

#ifdef TCOS_INTEL_NPU
// The wall clock in microseconds, which the NPU's firmware keeps its time from (0 while the clock is unknown).
static uint64_t wall_clock_microseconds(void*) {
  const uint64_t at_boot = __atomic_load_n(&g_unix_us_at_boot, __ATOMIC_RELAXED);
  return at_boot ? at_boot + hardware::uptime_us() : 0;
}
#endif

static uint64_t wall_clock_seconds(void*) {
  const uint64_t at_boot = __atomic_load_n(&g_unix_us_at_boot, __ATOMIC_RELAXED);
  return at_boot ? (at_boot + hardware::uptime_us()) / 1000000ull : 0;
}

// Unpredictable bytes from the timing of things, for machines whose CPU has neither RDSEED nor RDRAND (QEMU's default CPU, for one): the cycle
// counter sampled around short waits, hashed. Weaker than a hardware generator, and good enough for what SMB uses it for (client nonces).
struct TimingEntropy final : crypto::IEntropySource {
  bool read(ByteView out) override {
    uint8_t pool[64] = {};
    for (uint64_t i = 0; i < out.size(); ++i) {
      for (int round = 0; round < 24; ++round) {
        const uint64_t t = __builtin_ia32_rdtsc() ^ (hardware::uptime_us() << 17);
        pool[(i + round) % 64] = static_cast<uint8_t>(pool[(i + round) % 64] * 31 + (t ^ (t >> 7) ^ (t >> 15)));
        hardware::delay_us(1);
      }
      uint8_t digest[32];
      crypto::hash(crypto::HashKind::Sha256, ConstByteView(pool, sizeof pool), digest);
      out[i] = digest[i % 32];
    }
    return true;
  }
};

// The local clock as a Windows FILETIME (100 ns steps since 1601), the way SMB logins state the time.
static uint64_t ssh_agent_clock_ms(void*) { return hardware::uptime_us() / 1000; }

static uint64_t smb_filetime(void* context) {
  desktop::DateTime t;
  if (!read_local_time(context, &t)) return 0;
  int64_t y = t.year, m = t.month;
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.day - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + doe - 719468;   // since 1970
  const uint64_t seconds = static_cast<uint64_t>(days) * 86400 + t.hour * 3600u + t.minute * 60u + 11644473600ull;
  return seconds * 10000000ull;
}

// Seconds since 1970 for certificate dates (the local clock; 0 when it cannot be read, which skips the date checks).
static uint64_t unix_seconds(void* context) {
  const uint64_t filetime = smb_filetime(context);
  return filetime ? filetime / 10000000ull - 11644473600ull : 0;
}

struct SmbLoginContext {
  network::SmbFileSystem* smb;
};
static bool on_smb_login(void* context, StringView server, StringView user, StringView password) {
  static_cast<SmbLoginContext*>(context)->smb->set_credentials(server, user, password);
  return true;
}

// Network filesystems that sign in with a user name and a password (SFTP, FTPS) share this.
template <class Fs>
struct PasswordLoginContext {
  Fs* fs;
};
template <class Fs>
static bool on_password_login(void* context, StringView server, StringView user, StringView password) {
  static_cast<PasswordLoginContext<Fs>*>(context)->fs->set_credentials(server, user, password);
  return true;
}

// File Transfer's way to the settings of the SFTP and FTP file systems (desktop::ITransferAccess): who signs in to a server and with what
// (a password, a private key, answers to the server's questions), through which proxy, with how many connections, how an FTP connection is
// secured and its data connections are made, and the identities of the servers accepted so far. It is also the SFTP file system's prompter:
// a server's questions go to the File Transfer window that is connecting to that server.
class TransferAccess final : public desktop::ITransferAccess, public network::ISshPrompter {
 public:
  TransferAccess(allocators::IAllocator& allocator, network::SftpFileSystem& sftp, network::FtpFileSystem& ftp, network::HostTrust& trust, network::SshAgent& agent)
      : allocator_(allocator), sftp_(sftp), ftp_(ftp), trust_(trust), agent_(agent), prompters_(allocator) {
    sftp_.set_prompter(this);
  }
  ~TransferAccess() { sftp_.set_prompter(nullptr); }

  filesystem::Status sign_in(const desktop::Site& site, const desktop::TransferLogin& login) override {
    String server(allocator_);
    network::ProxySettings proxy(allocator_);
    if (!desktop::TransferSites::server_name(site, &server)) [[unlikely]] return filesystem::Status::OutOfMemory;
    if (site.proxy != desktop::SiteProxy::None) {
      // (SiteProxy and ProxyKind name the same kinds in the same order)
      static constexpr network::ProxyKind kKinds[desktop::kSiteProxyCount] = {network::ProxyKind::None, network::ProxyKind::Socks5, network::ProxyKind::Socks4a,
                                                                             network::ProxyKind::HttpConnect};
      proxy.kind = kKinds[static_cast<uint8_t>(site.proxy) % desktop::kSiteProxyCount];
      proxy.port = site.proxy_port;
      if (!proxy.host.assign(site.proxy_host.view()) || !proxy.user.assign(site.proxy_user.view()) || !proxy.password.assign(login.proxy_password)) [[unlikely]]
        return filesystem::Status::OutOfMemory;
    }
    if (site.protocol == desktop::SiteProtocol::Sftp) {
      SharedPointer<network::SshPrivateKey> key;
      if (login.key_file.size() != 0) {
        filesystem::Status status = network::SshPrivateKey::parse(login.key_file, login.passphrase, allocator_, &key);
        if (status == filesystem::Status::Ok && login.certificate.size() != 0) status = key->set_certificate(login.certificate);
        if (status != filesystem::Status::Ok) return status;
      }
      sftp_.forget(server.view());
      if (!set_prompter(server.view(), login.prompter)) [[unlikely]] return filesystem::Status::OutOfMemory;
      sftp_.set_proxy(server.view(), proxy);
      sftp_.set_connection_limit(server.view(), login.connections);
      if (key) sftp_.set_identity(server.view(), key);
      // A site says whether the agent's keys sign in to it: they are not offered to servers that were given another way.
      sftp_.set_agent_use(server.view(), login.use_agent);
      if (login.has_login) sftp_.set_credentials(server.view(), login.user, login.password);
      return filesystem::Status::Ok;
    }
    static constexpr network::FtpSecurity kSecurity[desktop::kSiteProtocolCount] = {network::FtpSecurity::Auto, network::FtpSecurity::ExplicitTls, network::FtpSecurity::ImplicitTls,
                                                                                  network::FtpSecurity::Plain};
    ftp_.forget(server.view());
    ftp_.set_security(server.view(), kSecurity[static_cast<uint8_t>(site.protocol) % desktop::kSiteProtocolCount]);
    ftp_.set_data_mode(server.view(), site.active_mode ? network::FtpDataMode::Active : network::FtpDataMode::Passive);
    ftp_.set_proxy(server.view(), proxy);
    ftp_.set_connection_limit(server.view(), login.connections);
    if (site.active_mode) {
      // Where the server connects to: the address from the settings (the user forwards the ports), or found automatically, through the
      // router when this computer is behind one. A setting that cannot be used is said, not passed over.
      network::Ipv4Address address = network::kAnyAddress;
      const bool given = !login.active_address.empty();
      if (given && !network::parse_ipv4(login.active_address, &address)) return filesystem::Status::InvalidArgument;
      const network::IpAddress fixed(address);
      if (!ftp_.set_active_address(server.view(), given ? network::FtpActiveAddress::Fixed : network::FtpActiveAddress::Automatic, fixed)) return filesystem::Status::InvalidArgument;
      if (login.active_first_port != 0 && !ftp_.set_active_ports(server.view(), login.active_first_port, login.active_last_port)) return filesystem::Status::InvalidArgument;
    }
    if (login.has_login) ftp_.set_credentials(server.view(), login.user, login.password);
    return filesystem::Status::Ok;
  }
  void sign_out(const desktop::Site& site) override {
    String server(allocator_);
    if (!desktop::TransferSites::server_name(site, &server)) [[unlikely]] return;
    if (site.protocol == desktop::SiteProtocol::Sftp) {
      static_cast<void>(set_prompter(server.view(), nullptr));
      sftp_.forget(server.view());
    } else {
      ftp_.forget(server.view());
    }
  }
  bool trust_key(const desktop::Site& site, String* key) override {
    String server(allocator_);
    if (site.protocol == desktop::SiteProtocol::FtpPlain || !desktop::TransferSites::server_name(site, &server)) return false;   // (a plain connection shows no identity)
    return site.protocol == desktop::SiteProtocol::Sftp ? network::SftpFileSystem::trust_key(server.view(), key) : network::FtpFileSystem::trust_key(server.view(), key);
  }
  network::HostTrust* trust() override { return &trust_; }
  filesystem::Status home_folder(const desktop::Site& site, String* out) override {
    String server(allocator_);
    if (!desktop::TransferSites::server_name(site, &server)) [[unlikely]] return filesystem::Status::OutOfMemory;
    return site.protocol == desktop::SiteProtocol::Sftp ? sftp_.home_folder(server.view(), out) : ftp_.home_folder(server.view(), out);
  }

  // --- The key agent
  bool agent_available() override { return true; }
  bool agent_keys(List<desktop::TransferAgentKey>* out) override {
    List<SharedPointer<network::SshAgentIdentity>> held(allocator_);
    const network::SshAgentResult result = agent_.identities(&held);
    if (result == network::SshAgentResult::Locked) return true;   // (a Linux program locked it: it shows nothing until that program unlocks it)
    if (result != network::SshAgentResult::Ok) [[unlikely]] return false;
    for (const SharedPointer<network::SshAgentIdentity>& identity : held.view()) {
      desktop::TransferAgentKey key(allocator_);
      if (!key.name.assign(identity->comment.view()) || !key.type.assign(identity->algorithm.view()) || !key.fingerprint.assign(identity->fingerprint_text.view()) ||
          !out->push_back(util::move(key))) [[unlikely]]
        return false;
    }
    return true;
  }
  filesystem::Status agent_add(ConstByteView key_file, StringView passphrase, ConstByteView certificate, StringView name) override {
    SharedPointer<network::SshPrivateKey> key;
    filesystem::Status status = network::SshPrivateKey::parse(key_file, passphrase, allocator_, &key);
    if (status == filesystem::Status::Ok && certificate.size() != 0) status = key->set_certificate(certificate);
    if (status != filesystem::Status::Ok) return status;
    uint8_t print[32];
    String text(allocator_);
    SharedPointer<network::SshAgentIdentity> same;
    if (!key->fingerprint(print) || !network::SshAgent::fingerprint_text(print, &text)) [[unlikely]] return filesystem::Status::OutOfMemory;
    if (find_identity(text.view(), &same)) return filesystem::Status::AlreadyExists;
    switch (agent_.add(key, name)) {
      case network::SshAgentResult::Ok: return filesystem::Status::Ok;
      case network::SshAgentResult::Locked: return filesystem::Status::AccessDenied;
      case network::SshAgentResult::Full: return filesystem::Status::NoSpace;
      case network::SshAgentResult::Unsupported: return filesystem::Status::Unsupported;
      default: return filesystem::Status::OutOfMemory;
    }
  }
  bool agent_remove(StringView fingerprint) override {
    SharedPointer<network::SshAgentIdentity> identity;
    return find_identity(fingerprint, &identity) && agent_.remove(identity->public_blob.view()) == network::SshAgentResult::Ok;
  }
  void agent_remove_all() override { static_cast<void>(agent_.remove_all()); }

  // network::ISshPrompter (on the thread that connects)
  bool answer(StringView host, StringView name, StringView instruction, const List<network::SshPrompt>& prompts, List<String>* answers) override {
    desktop::ITransferPrompter* prompter = prompter_of(host);
    if (!prompter) return false;
    List<desktop::TransferPrompt> asked(allocator_);
    for (const network::SshPrompt& prompt : prompts.view()) {
      desktop::TransferPrompt copy(allocator_);
      copy.echo = prompt.echo;
      if (!copy.text.assign(prompt.text.view()) || !asked.push_back(util::move(copy))) [[unlikely]] return false;
    }
    return prompter->answer(name, instruction, asked, answers);
  }
  void banner(StringView host, StringView text) override {
    if (desktop::ITransferPrompter* prompter = prompter_of(host)) prompter->banner(text);
  }

 private:
  struct Asker {
    explicit Asker(allocators::IAllocator& allocator) : server(allocator) {}
    String server;
    desktop::ITransferPrompter* prompter = nullptr;
  };
  bool find_identity(StringView fingerprint, SharedPointer<network::SshAgentIdentity>* out) {
    List<SharedPointer<network::SshAgentIdentity>> held(allocator_);
    if (agent_.identities(&held) != network::SshAgentResult::Ok) return false;
    for (const SharedPointer<network::SshAgentIdentity>& identity : held.view())
      if (identity->fingerprint_text.view().equals(fingerprint)) {
        *out = identity;
        return true;
      }
    return false;
  }
  // Who answers for `server` from now on (nullptr: nobody).
  bool set_prompter(StringView server, desktop::ITransferPrompter* prompter) {
    kernel::ScopedMutex lock(mutex_);
    for (uint64_t i = 0; i < prompters_.count(); ++i)
      if (prompters_[i].server.view().equals_ignore_case(server)) {
        if (prompter) prompters_[i].prompter = prompter;
        else prompters_.remove_at(i);
        return true;
      }
    if (!prompter) return true;
    Asker asker(allocator_);
    asker.prompter = prompter;
    return asker.server.assign(server) && prompters_.push_back(util::move(asker));
  }
  desktop::ITransferPrompter* prompter_of(StringView server) {
    kernel::ScopedMutex lock(mutex_);
    for (const Asker& asker : prompters_.view())
      if (asker.server.view().equals_ignore_case(server)) return asker.prompter;
    return nullptr;
  }

  allocators::IAllocator& allocator_;
  network::SftpFileSystem& sftp_;
  network::FtpFileSystem& ftp_;
  network::HostTrust& trust_;
  network::SshAgent& agent_;
  kernel::Mutex mutex_;
  List<Asker> prompters_;
};

struct NfsLoginContext {
  network::NfsFileSystem* nfs;
};
static uint32_t parse_id(StringView text) {
  uint64_t v = 0;
  bool any = false;
  for (char c : text) {
    if (c < '0' || c > '9') break;
    v = v * 10 + static_cast<uint32_t>(c - '0');
    any = true;
    if (v > 0xFFFFFFFEull) return 65534;
  }
  return any ? static_cast<uint32_t>(v) : 65534u;
}
static bool on_nfs_login(void* context, StringView server, StringView uid, StringView gid) {
  static_cast<NfsLoginContext*>(context)->nfs->set_credentials(server, parse_id(uid), parse_id(gid));
  return true;
}

// The boot thread's stack. The firmware's own is small (128 KiB under EDK2) with the firmware's pool below it, and kernel_main's frame alone takes most of
// that: anything deep called from it wrote past the end, over the firmware's data, and the next firmware call faulted. So the entry point takes memory
// from the firmware for a stack of its own and runs everything on that. The firmware still knows the memory as allocated, so the RAM pool does not
// claim it, and calls into the firmware from this stack are ordinary calls.
extern "C" efi::Status tcos_call_on_stack(efi::Status (*function)(efi::Handle, efi::SystemTable*), efi::Handle image, efi::SystemTable* st, uint64_t stack_top);
namespace {
constexpr uint64_t kBootStackBytes = 4ull << 20;
constexpr uint64_t kBootStackPage = 4096;
uint64_t g_boot_stack = 0;   // its lowest address; 0 while the firmware's stack is in use
}  // namespace

// An unattended test run (scripts/qemu-run.py asked for it through fw_cfg: hardware::QemuTestExit) ends when its program or selftest has: the
// machine shuts down in order, so what was written reaches the disk, and QEMU's exit status then says whether it passed. A test on a real machine
// (scripts/hil-run.py: hardware_test::Service) ends the same way, and its runner reads the result from the line. Nothing happens otherwise.
[[maybe_unused]] static void end_unattended_run(desktop::Desktop& shell, bool passed) {
  if (!hardware::QemuTestExit::probe() && !hardware_test::service()) return;
  console::puts(passed ? "test-exit: passed, shutting down\n" : "test-exit: failed, shutting down\n");
  hardware::QemuTestExit::set_pending(passed ? hardware::QemuTestExit::kPassed : hardware::QemuTestExit::kFailed);
  if (hardware_test::Service* test = hardware_test::service()) test->request_end();
  shell.request_shutdown();
}

static efi::Status kernel_main(efi::Handle image, efi::SystemTable* st);

// The firmware's device path at `path` as bytes, its End node included: at most 4 KiB, and empty when no End node comes before that or a node
// is shorter than its header. (An ABI boundary: the firmware hands a pointer and no length, so the nodes are walked to find it.)
static ConstByteView firmware_device_path(const void* path) {
  constexpr uint64_t kLimit = 4096;
  const uint8_t* bytes = static_cast<const uint8_t*>(path);
  for (uint64_t at = 0; at + 4 <= kLimit;) {
    const uint16_t length = uint16_t(bytes[at + 2] | bytes[at + 3] << 8);
    if (length < 4) [[unlikely]] return {};
    if (bytes[at] == 0x7F && bytes[at + 1] == 0xFF) return ConstByteView(bytes, at + 4);
    at += length;
  }
  return {};
}

extern "C" efi::Status efi_main(efi::Handle image, efi::SystemTable* st) {
  uint64_t stack = 0xFFFFFFFFull;   // below 4 GiB: mapped by every firmware, before the kernel's own page tables add the rest
  if (st->boot_services->allocate_pages(efi::AllocateType::MaxAddress, efi::MemoryType::LoaderData, kBootStackBytes / kBootStackPage, &stack) != efi::kSuccess)
    return kernel_main(image, st);   // (no memory for it: the firmware's stack, as before)
  g_boot_stack = stack;
  return tcos_call_on_stack(kernel_main, image, st, stack + kBootStackBytes);
}

static efi::Status kernel_main(efi::Handle image, efi::SystemTable* st) {
  console::init(st);
  hardware::delay_init(st);  // timing that works on every core, before anything waits
  st->boot_services->set_watchdog_timer(0, 0, 0, nullptr);  // no 5-minute reset

  efi::LoadedImage* li = nullptr;
  st->boot_services->handle_protocol(image, &efi::kLoadedImageGuid,
                                     reinterpret_cast<void**>(&li));
  if (li) {
    g_image_base = reinterpret_cast<uint64_t>(li->image_base);
    g_image_size = li->image_size;
    // The PE header at the start of the image (the firmware loaded all of it there, li->image_size bytes): the COFF header's TimeDateStamp, the PE32+ optional
    // header's ImageBase and CheckSum.
    const ConstByteView image(static_cast<const uint8_t*>(li->image_base), li->image_size);
    auto u32_at = [&](uint64_t at) -> uint32_t { const ConstByteView v = image.subview(at, 4); return uint32_t(v[0]) | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24; };
    if (image.size() >= 0x40) {
      const uint64_t nt = u32_at(0x3C);
      if (nt < image.size() && image.size() - nt >= 0x18 + 0x44 && u32_at(nt) == 0x00004550u && (u32_at(nt + 0x18) & 0xFFFF) == 0x20B) {
        g_image_timestamp = u32_at(nt + 8);
        g_image_default_base = uint64_t(u32_at(nt + 0x18 + 0x18)) | uint64_t(u32_at(nt + 0x18 + 0x1C)) << 32;
        g_image_checksum = u32_at(nt + 0x18 + 0x40);
      }
    }
  }

  // The partition the firmware loaded this image from: the disk the system runs from (hardware::boot_partition, docs/Installer.md).
  bool boot_partition_known = false;
  install::HardDriveNode boot_hd;
  if (li && li->device_handle) {
    void* path = nullptr;
    if (st->boot_services->handle_protocol(li->device_handle, &efi::kDevicePathGuid, &path) == efi::kSuccess && path) {
      const ConstByteView bytes = firmware_device_path(path);
      if (install::find_hard_drive_node(bytes, &boot_hd)) {
        hardware::set_boot_partition(boot_hd.partition_guid);
        boot_partition_known = true;
      }
    }
  }

  // A test on a real machine: its request is read, and the log captured for it, before the first line is printed.
  hardware_test::Service hardware_test;
  if (li) hardware_test.read_request(st, li->device_handle);

  // Line parsed by scripts/tcos.gdb to relocate symbols.
  console::puts("TCOS_IMAGE_BASE=");
  console::put_hex(g_image_base);
  console::puts("\n");
  console::puts("TheoryCraftOS: initializing hardware\n");

#ifdef TCOS_DEBUG_WAIT
  // Gives a debugger time to attach (IDE) or lets you flip the flag by hand.
  console::puts("Waiting for debugger...\n");
  for (int i = 0; i < TCOS_DEBUG_WAIT * 10 && !g_debugger_attached; ++i)
    hardware::delay_us(100000);
#endif

  if (boot_partition_known) {
    FixedString<37> guid_text;
    install::format_guid(boot_hd.partition_guid, &guid_text);
    Entry(Level::Info, "Boot").text("started from GPT partition ").dec(boot_hd.partition_number).text(" (").text(guid_text.view()).text(")");
  } else {
    Entry(Level::Info, "Boot").text("the firmware did not name a GPT partition it started from");
  }
  Entry(Level::Info, "Firmware").text("UEFI ").dec(st->hdr.revision >> 16).text(".").dec((st->hdr.revision & 0xFFFF) / 10);

  // Memory first: the PCI bus keeps its device list in it. (Nothing is lost by
  // being quiet for a moment; log lines also go to the debug console.)
  // Objects live on this stack for the life of the OS; nothing needs static constructors.
  hardware::SystemRam ram(st);
  if (!ram.initialize()) {
    Entry(Level::Fault, "RAM").text("initialization failed");
    return efi::kBufferTooSmall;
  }
  allocators::Allocator allocator(ram);
#if defined(__x86_64__)
  kernel::usermode::set_memory_source(
      [](void* context, uint64_t* total_bytes, uint64_t* free_bytes) {      // (what Windows programs are told about the machine's memory)
        const allocators::Allocator& heap = *static_cast<const allocators::Allocator*>(context);
        *total_bytes = heap.total_bytes();
        *free_bytes = heap.free_bytes();
      },
      &allocator);
#endif
  if (!allocator.initialize()) {
    Entry(Level::Fault, "Allocator").text("initialization failed");
    return efi::kBufferTooSmall;
  }
  Entry(Level::Ok, "RAM").size(ram.total_bytes()).text(" total, ").size(ram.usable_bytes()).text(" in the allocator pool");

  // Page tables: the firmware identity-maps its memory map, and we add what it left out. First the memory above 4 GiB the RAM class claimed: it goes to the
  // allocator's high pool, which serves everything except what devices read by themselves (allocate_dma stays below 4 GiB).
  kernel::PageTables paging(kernel::cpu_paging_host(), allocator);
  const bool paging_ok = paging.initialize();
  if (!paging_ok) Entry(Level::Warning, "Paging").text("5-level paging: memory above 4 GiB and MMIO mapping are not used");
  // The lowest page of the boot stack is taken out of the page tables: running off its end stops the machine there instead of writing over what lies below.
  if (paging_ok && g_boot_stack && !paging.unmap(g_boot_stack, kBootStackPage)) Entry(Level::Warning, "Paging").text("the boot stack has no guard page");
  uint64_t high_bytes = 0;
  for (uint32_t i = 0; paging_ok && i < ram.extra_region_count(); ++i) {
    const hardware::MemoryRegion r = ram.extra_region(i);
    // (a region the firmware did not map after all is mapped here; one it did map is left as it is)
    if (paging.map_missing(r.base, r.bytes, kernel::PageAttributes()) && paging.is_mapped(r.base, r.bytes) && allocator.add_region(reinterpret_cast<void*>(r.base), r.bytes))
      high_bytes += r.bytes;
  }
  if (high_bytes) Entry(Level::Ok, "RAM").size(high_bytes).text(" above 4 GiB for ordinary allocations (").size(allocator.free_bytes_low()).text(" below 4 GiB left for DMA)");

  // The CPU, then the scheduler.
  hardware::SystemCpu system_cpu(st);
  hardware::ICentralProcessingUnit& cpu = system_cpu.cpu();
  if (!cpu.initialize()) {
    Entry(Level::Fault, "CPU").text("initialization failed");
    return efi::kBufferTooSmall;
  }
  {
    uint32_t efficiency = 0;
    for (uint32_t i = 0; i < cpu.core_count(); ++i) efficiency += cpu.core_kind(i) == hardware::CoreKind::Efficiency;
    Entry e(Level::Ok, "CPU");
    e.text(cpu.name()).text(" ").text(cpu.model()).text(", ").dec(cpu.core_count()).text(" cores");
    if (efficiency) e.text(" (").dec(efficiency).text(" efficiency)");
  }
  // The allocator is lock-free (LLFree frames under per-core size-class caches), so every core, thread and interrupt handler uses it
  // directly; it only needs to know which core calls, to pick that core's caches and frame reservations.
  allocators::IAllocator& shared_allocator = allocator;
  allocator.set_core_source(kernel::current_core);

  // Code memory for the JIT compilers (emulator, JavaScript and WebAssembly VMs): up to 16 MiB of code in 2 MiB windows taken on first use, W^X through
  // the page tables. Nothing is allocated until something compiles. From here on the page tables flush every core's TLB by inter-processor interrupt
  // (the JIT's permission changes included, so the code memory needs no shootdown of its own), and free the tables that changes unlink.
  jit::CodePool jit_pool(shared_allocator, 8);
  jit::CrossCoreTlbShootdown tlb_shootdown(kernel::cpu_paging_host());
  paging.set_shootdown(&tlb_shootdown);
  jit::KernelCodeMemory jit_code(paging, jit_pool, kernel::cpu_paging_host().nx_enabled());
  if (paging_ok) jit::set_kernel_code_memory(&jit_code);

  // Then the display, so everything after it appears on screen. Falls back to the
  // firmware text console if no GPU class can drive a framebuffer.
  hardware::SystemPciBus system_pci(st, shared_allocator);
  hardware::IPciBus& pci = system_pci.pci();
  // Device registers the firmware left unmapped (64-bit BARs placed above its map) become reachable before any driver wants them.
  hardware::MmioMapper mmio(paging, ram);
  if (paging_ok) {
    const uint32_t mapped_bars = hardware::pci_map_all_bars(pci, mmio);
    // (user mappings of device memory a host hands out write-combined need the PAT's write-combining entry: VirtGpuSession's host blobs)
    process::UserPageTables::set_write_combining(paging.enable_write_combining());
    if (mapped_bars) Entry(Level::Info, "MMIO").dec(mapped_bars).text(" BAR(s) mapped that the firmware had not mapped");
  }
  struct MmioRegisterMapper final : hardware::IRegisterMapper {
    hardware::MmioMapper& mapper;
    const kernel::PageTables& tables;
    MmioRegisterMapper(hardware::MmioMapper& m, const kernel::PageTables& t) : mapper(m), tables(t) {}
    bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override { return mapper.ensure_mapped(physical, length, region); }
    bool map_uncached(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
      kernel::PageMapping after;
      return mapper.map(physical, length, hardware::MmioKind::Registers, region) && tables.query(physical, &after) && after.attributes.cache == kernel::CacheMode::Uncached &&
             tables.query(physical + length - 1, &after) && after.attributes.cache == kernel::CacheMode::Uncached;
    }
    bool map_cached(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
      kernel::PageMapping after;
      return mapper.map(physical, length, hardware::MmioKind::Cached, region) && tables.query(physical, &after) && after.attributes.cache == kernel::CacheMode::WriteBack &&
             tables.query(physical + length - 1, &after) && after.attributes.cache == kernel::CacheMode::WriteBack;
    }
    bool combine_writes(uint64_t physical, uint64_t length) override {
      kernel::PageMapping before, after;
      hardware::MmioRegion region;
      (void)tables.query(physical, &before);
      const bool ok = mapper.map(physical, length, hardware::MmioKind::FrameBuffer, &region) && tables.query(physical, &after) &&
                      after.attributes.cache == kernel::CacheMode::WriteCombining;
      static constexpr const char* kTypes[] = {"write-back", "write-through", "uncached", "write-combining"};
      static_assert(uint32_t(kernel::CacheMode::WriteBack) == 0 && uint32_t(kernel::CacheMode::WriteThrough) == 1 && uint32_t(kernel::CacheMode::Uncached) == 2 &&
                    uint32_t(kernel::CacheMode::WriteCombining) == 3);
      Entry(Level::Info, "GPU").text("screen memory: ").text(ok ? "write-combining" : "left as it was mapped")
          .text(" (the firmware's mapping: ").text(before.present ? kTypes[uint32_t(before.attributes.cache) & 3] : "none").text(")");
      return ok;
    }
  } register_mapper(mmio, paging);
  // Before any driver gives a device an address: the IOMMU, which lets devices reach only the memory meant for them (docs/Iommu.md). Without the option,
  // or where it cannot be set up, it is off: one that the firmware left translating would stop every driver.
  hardware::DmaProtection dma_protection(shared_allocator, cpu);
  if (paging_ok) {
    hardware::AcpiTables remapping_tables(st);
    hardware::DmaProtection::Machine machine;
    if (remapping_tables.initialize()) {
      machine.ivrs = remapping_tables.find("IVRS");
      machine.dmar = remapping_tables.find("DMAR");
    }
    hardware::DmaRemappingUnit units[hardware::kMaxDmaRemappingUnits];
    const uint32_t unit_count = hardware::find_dma_remapping_units(machine.ivrs, machine.dmar, units);
    bool left_on = false;
    for (uint32_t i = 0; i < unit_count; ++i) {
      hardware::MmioRegion window;
      left_on |= register_mapper.map_registers(units[i].base, hardware::kDmaRemappingRegisterBytes, &window) && hardware::dma_remapping_on(units[i].kind, window);
    }
    if (left_on) {   // (the firmware's drivers work through its own tables: they have to let go before those are replaced or turned off)
      hardware::release_devices_from_firmware(st, pci);
      Entry(Level::Info, "IOMMU").text("the firmware left it on: its drivers let go of their devices");
    }
#ifdef TCOS_IOMMU
    List<uint8_t> firmware_driven(shared_allocator);
    bool noted = true;
    hardware::PciDeviceInfo function;
    for (uint32_t i = 0; (!machine.ivrs.empty() || !machine.dmar.empty()) && pci.pci_device(i, &function); ++i)
      noted &= firmware_driven.push_back(hardware::firmware_drives(st, function.address));
    machine.mapper = &register_mapper;
    machine.pci = &pci;
    machine.pcie = system_pci.pcie();
    machine.firmware_driven = firmware_driven.view();
    constexpr uint64_t kGiB = 1ull << 30;
    for (uint64_t at = 0; at < 4096 * kGiB; at += kGiB)
      if (ram.overlaps_memory(at, kGiB)) machine.memory_end = at + kGiB;
    using Result = hardware::DmaProtection::Result;
    Result result = noted ? dma_protection.start(machine) : Result::NoMemory;
    if (result == Result::On && !allocator.set_device_memory_observer(&dma_protection)) {   // (a driver that started before this point: a mistake in the order here)
      dma_protection.stop();
      result = Result::Unsupported;
    }
    if (result == Result::On) {
      Entry e(Level::Ok, "IOMMU");
      e.text(dma_protection.kind() == hardware::DmaRemappingUnit::Kind::AmdVi ? "AMD-Vi, " : "VT-d, ").dec(dma_protection.unit_count()).text(" unit(s): devices reach only their own memory");
      if (dma_protection.units_left_on()) e.text(" (the firmware had left it on)");
      e.text("; ").dec(dma_protection.firmware_functions()).text(" function(s) with the firmware's drivers reach all");
    } else if (result != Result::NoUnits) {
      Entry(Level::Warning, "IOMMU").text("off, devices reach all memory: ")
          .text(result == Result::NoRegisters ? "its registers cannot be reached" : result == Result::Unsupported ? "its tables are of a kind this kernel does not write"
                : result == Result::NoMemory ? "no memory for its tables" : "a unit does not answer, and may stop devices");
    }
#else
    for (uint32_t i = 0; i < unit_count; ++i) {
      hardware::MmioRegion window;
      const bool ok = register_mapper.map_registers(units[i].base, hardware::kDmaRemappingRegisterBytes, &window) &&
                      hardware::let_interrupt_messages_pass(units[i].kind, window) != hardware::DmaRemappingOutcome::Stuck &&
                      hardware::turn_off_dma_remapping(units[i].kind, window) != hardware::DmaRemappingOutcome::Stuck;
      Entry(ok ? Level::Info : Level::Warning, "IOMMU").hex(units[i].base).text(ok ? ": off (this build does not use it)" : ": cannot be turned off");
    }
#endif
    // A device reaches memory only through bridges that pass its requests on; a firmware switches that on only for the devices it used itself.
    hardware::PciDeviceInfo bridge;
    for (uint32_t i = 0; pci.pci_device(i, &bridge); ++i) {
      if (bridge.class_code != 0x06 || bridge.subclass != 0x04) continue;
      const uint32_t command = pci.read32(bridge.address, 0x04) & 0xFFFF;   // (the status half is write-1-to-clear)
      if ((command & 0x6) != 0x6) pci.write32(bridge.address, 0x04, command | 0x6);   // memory space, bus master
    }
  }
  // What the IOMMU refused since the last look, a line each; a device that goes on and on gets its first ones only.
  uint32_t iommu_faults = 0;
  auto report_iommu_faults = [&] {
    constexpr uint32_t kMostLines = 64;
    hardware::IommuFault fault;
    bool lost = false;
    for (uint32_t i = 0; i < 256 && dma_protection.next_fault(&fault, &lost); ++i) {
      if (++iommu_faults > kMostLines) continue;
      Entry e(Level::Warning, "IOMMU");
      if (fault.request) {
        e.text("stopped PCI ").hex(fault.requester >> 8).text(":").hex((fault.requester >> 3) & 31).text(".").dec(fault.requester & 7);
        e.text(fault.write ? " writing to " : " reading ").hex(fault.address).text(", reason ").dec(fault.reason);
      } else {
        e.text("error ").dec(fault.reason).text(" at ").hex(fault.address);
      }
      if (iommu_faults == kMostLines) e.text(" (no more of these are shown)");
    }
    if (lost && iommu_faults < kMostLines) Entry(Level::Warning, "IOMMU").text("stopped more requests than it could note");
    static bool said_broken = false;
    if (dma_protection.broken() && !said_broken) {
      said_broken = true;
      Entry(Level::Warning, "IOMMU").text("a unit stopped answering: memory that devices had is not used again");
    }
  };
  // Intel integrated GPUs get native mode setting through their registers; the others use the framebuffer the firmware set up.
  hardware::SystemGpu system_gpu(st, pci, shared_allocator, paging_ok ? &register_mapper : nullptr);
  hardware::IGraphicsProcessingUnit* gpu = system_gpu.gpu();
  if (gpu) {
    // Switch to the monitor's own best mode (its EDID's native timing) if the GPU offers it, as Windows does; for a virtual display (a virtual machine's
    // window, QEMU's xres/yres) to the size the host gave it, as a Linux guest does; else to 1024x768. The screen is cleared by a mode change, so do it
    // before anything is printed.
    uint32_t want_width = 1024, want_height = 768;
    if (hardware::IMonitorSource* source = gpu->monitor_source()) {
      hardware::ConnectorInfo first;
      if (source->connector_count() && source->connector_info(0, &first) && first.connected) {
        if (first.type == hardware::ConnectorType::Virtual && first.preferred_width && first.preferred_height) {
          want_width = first.preferred_width;
          want_height = first.preferred_height;
        } else {
          uint8_t edid_bytes[512];
          const uint32_t edid_size = source->read_edid(0, ByteView(edid_bytes));
          hardware::EdidInfo edid;
          hardware::EdidTiming native;
          if (edid_size && hardware::parse_edid(ConstByteView(edid_bytes).first(edid_size), &edid) && edid.best_timing(&native) &&
              native.width <= hardware::SystemMonitors::kMaxMonitorWidth && native.height <= hardware::SystemMonitors::kMaxMonitorHeight) {
            want_width = native.width;
            want_height = native.height;
          }
        }
      }
    }
    // (a host size the GPU has no mode for, or a mode it refuses: 1024x768 as for a real monitor)
    auto switch_to = [gpu](uint32_t width, uint32_t height) {
      for (uint32_t i = 0; i < gpu->mode_count(); ++i) {
        hardware::DisplayMode m;
        if (gpu->mode_info(i, &m) && m.width == width && m.height == height && gpu->set_mode(i)) return true;
      }
      return false;
    };
    if (!switch_to(want_width, want_height) && (want_width != 1024 || want_height != 768)) (void)switch_to(1024, 768);
    console::use_gpu(gpu);
    show_boot_logo(shared_allocator);
    console::puts("TheoryCraftOS: initializing hardware\n");
    bootlog::replay();  // the mode change cleared what was logged so far
    {
      Entry e(Level::Ok, "GPU");
      e.text(gpu->name()).text(", ").dec(gpu->width()).text("x").dec(gpu->height()).text(", ").dec(gpu->mode_count()).text(" modes");
      if (gpu->width() != want_width || gpu->height() != want_height) e.text(" (the monitor's ").dec(want_width).text("x").dec(want_height).text(" is not one of them)");
    }
    if (hardware::AmdGpu* amd = system_gpu.amd_gpu())
      Entry(amd->native_available() ? Level::Ok : Level::Info, "GPU").text(amd->native_available() ? "display engine: own framebuffer in video memory (AMD DCN 1.0), the firmware sets the modes" : "firmware framebuffer (own framebuffer needs a Raven-family APU)");
    if (hardware::IntelGpu* intel = system_gpu.intel_gpu())
      Entry(intel->native_available() ? Level::Ok : Level::Info, "GPU").text(intel->native_available() ? "native mode setting (Intel display engine)" : "firmware framebuffer (native mode setting needs a supported Intel GPU)");
  } else {
    Entry(Level::Warning, "GPU").text("no usable display; using the firmware text console, the desktop needs a graphics display");
  }
  Entry(Level::Ok, pci.name()).dec(pci.device_count()).text(" devices");

  // Every display controller, not only the one on screen: the driver of each that has a native one is built beside the boot display's, and a discrete
  // GPU beside the CPU's graphics sleeps until something needs it.
  // The driver units (docs/Hardware/DriverArchitecture.md): every unit in the image says what it drives, and the host builds the instances. The
  // pool offers the host each adapter its own drivers leave; platform (ACPI) devices and the firmware files follow once ACPI and the volumes are up.
  static hardware::driver::DriverRegistry driver_registry;
  hardware::driver::register_all_units(driver_registry);
  static hardware::driver::KernelInterruptLines driver_interrupts;
  static hardware::driver::KernelTimeSource driver_time;
  // Firmware images come from the system volume, which is mounted later: until then (and after the volumes are gone) a read finds nothing.
  struct DriverFirmware final : hardware::driver::IFirmwareSource {
    hardware::driver::IFirmwareSource* files = nullptr;
    bool read(StringView name, ByteBuffer& out) override { return files && files->read(name, out); }
  };
  static DriverFirmware driver_firmware;
  hardware::driver::DriverServices driver_services;
  driver_services.allocator = &shared_allocator;
  driver_services.registers = paging_ok ? &register_mapper : nullptr;
  driver_services.time = &driver_time;
  driver_services.interrupts = &driver_interrupts;
  driver_services.firmware = &driver_firmware;
  driver_services.pci = &pci;
  driver_services.system_table = st;
  // (declared before the pool, which keeps pointers to its instances, so it goes after the pool)
  UniquePointer<hardware::driver::DriverHost> driver_host_storage = UniquePointer<hardware::driver::DriverHost>::make(shared_allocator, driver_registry, driver_services);
  hardware::driver::DriverHost* const driver_host = driver_host_storage.get();
  hardware::GpuPool gpu_pool(pci, shared_allocator);
  gpu_pool.initialize();
  gpu_pool.set_unit_drivers(driver_host);
  gpu_pool.bind(st, pci, system_gpu, paging_ok ? &register_mapper : nullptr);
  // A discrete GPU with no driver gets a probe (the chip, its memory and sensors, read while it is awake), and sleeps 5 s after its last use,
  // as Linux's runtime power management does; with a platform power handler (attached once the ACPI tables are loaded) its power is cut too.
  gpu_pool.manager().set_autosuspend_ms(hardware::GpuManager::kDefaultAutosuspendMs);
  (void)gpu_pool.bind_probes(st, pci, paging_ok ? &register_mapper : nullptr, hardware::make_vendor_gpu_probe);
  // On a hybrid machine the discrete GPU's link may idle in L0s/L1 where both ends support it (and every function accepts the exit latency); the
  // setting is put back after each power cut. (The firmware's choice is kept on machines with a single GPU.)
  if (gpu_pool.manager().is_hybrid())
    for (uint32_t i = 0; i < gpu_pool.count(); ++i)
      if (gpu_pool.node(i)->adapter.kind == hardware::GpuKind::Discrete && static_cast<int32_t>(i) != gpu_pool.manager().display_index() &&
          gpu_pool.manager().acquire(i)) {
        (void)gpu_pool.manager().enable_aspm(i);
        gpu_pool.manager().release(i);
      }
  // A GPU's HD-audio function (HDMI/DisplayPort audio of a discrete card) gets the HD-audio driver: busy until that driver says it sleeps
  // (see the audio set-up below), so the GPU is not cut off under it.
  for (uint32_t i = 0; i < gpu_pool.count(); ++i)
    for (uint32_t k = 0; k < gpu_pool.manager().companion_count(i); ++k) {
      const hardware::PciAddress f = gpu_pool.manager().companion(i, k);
      hardware::PciDeviceInfo info;
      for (uint32_t d = 0; pci.pci_device(d, &info); ++d)
        if (info.address.bus == f.bus && info.address.device == f.device && info.address.function == f.function && info.class_code == 0x04 && info.subclass == 0x03)
          (void)gpu_pool.manager().mark_function_busy(f, true);
    }
  if (gpu_pool.count() > 1) {
    for (uint32_t i = 0; i < gpu_pool.count(); ++i) {
      const hardware::GpuNode& n = *gpu_pool.node(i);
      Entry e(Level::Info, "GPU");
      e.text(n.probe ? n.probe->name() : n.adapter.name).text(" (").text(hardware::gpu_kind_name(n.adapter.kind))
          .text(static_cast<int32_t>(i) == gpu_pool.manager().display_index() ? ", display" : "");
      if (gpu_pool.manager().asleep(i)) e.text(", ").text(hardware::gpu_power_level_name(gpu_pool.manager().power_level(i)));
      if (n.probe && n.probe->vram_bytes()) e.text(", ").dec(n.probe->vram_bytes() >> 20).text(" MiB");
      if (n.probe && n.probe->connected_outputs()) e.text(", ").dec(n.probe->connected_outputs()).text(" monitor(s) on its outputs");
      e.text(n.gpu ? "" : n.probe ? ", no display driver" : ", no driver");
      if (n.probe && !StringView(n.probe->status()).equals(StringView("identified"))) e.text(", ").text(n.probe->status());
      if (gpu_pool.manager().companion_count(i)) e.text(", ").dec(gpu_pool.manager().companion_count(i)).text(" more function(s)");
      if (gpu_pool.manager().aspm_enabled(i)) e.text(", link power saving");
      e.text(")");
    }
  }

  // The monitors the display device has (their EDIDs tell what they are) and how they are arranged on the desktop. The layout is applied
  // just before the desktop starts, so that the boot console stays a plain screen.
  // The desktop spans the monitors of every other GPU with a display driver too (to the right of the display device's; see SystemMonitors.hpp).
  hardware::SystemMonitors monitors(gpu, shared_allocator);
  if (gpu) {
    const int32_t display_gpu = gpu_pool.manager().display_index();
    monitors.set_display_gpu_index(display_gpu >= 0 ? static_cast<uint32_t>(display_gpu) : 0);
    for (uint32_t i = 0; i < gpu_pool.count(); ++i) {
      hardware::IGraphicsProcessingUnit* other = gpu_pool.node(i)->gpu;
      // (a GPU with nothing lit yet that can drive the built-in panel is spanned too: its monitor appears when the display switch moves the panel)
      const bool waits_for_panel = gpu_pool.node(i)->panel && gpu_pool.node(i)->panel->has_panel_output();
      if (static_cast<int32_t>(i) != display_gpu && other && other != gpu && ((other->width() && other->height()) || waits_for_panel) && !monitors.add_gpu(other, i))
        Entry(Level::Warning, "Monitor").text("too many GPUs; the monitors of ").text(other->name()).text(" are not used");
    }
    monitors.initialize();
    for (uint32_t i = 0; i < monitors.count(); ++i) {
      const hardware::Monitor& m = monitors.monitor(i);
      Entry e(m.connected() ? Level::Ok : Level::Info, "Monitor");
      e.text(m.name());
      if (m.connector_name()[0]) e.text(" on ").text(m.connector_name());
      if (m.connected()) e.text(", ").dec(m.current_mode().width).text("x").dec(m.current_mode().height);
      else e.text(", not connected");
      if (m.edid() && m.width_mm()) e.text(", ").dec(m.width_mm()).text("x").dec(m.height_mm()).text(" mm");
      if (!m.edid() && m.connected() && monitors.multi_display()) e.text(", no EDID");
      if (monitors.gpu_count() > 1) e.text(", on GPU ").dec(m.gpu()).text(" (").text(monitors.device_name(m.id())).text(")");
    }
  }

#ifdef TCOS_SELFTESTS
  console::puts("Containers:\n");
  if (!run_container_demo(allocator)) console::puts("container self-check failed\n");
#endif

  // What the machine is (SMBIOS): its maker and model, and for a Framework laptop which one, read once and kept for the drivers that care.
  if (hardware::read_system_smbios(st)) {
    const hardware::SmbiosInfo& smbios = *hardware::system_smbios();
    Entry(Level::Ok, "System").text(smbios.manufacturer).text(" ").text(smbios.product).text(" (").text(hardware::smbios_chassis_type_name(smbios.chassis_type))
        .text("), BIOS ").text(smbios.bios_version).text(" ").text(smbios.bios_date).text(", SMBIOS ").dec(smbios.major).text(".").dec(smbios.minor);
    if (const hardware::framework::ModelInfo* framework_model = hardware::framework::identify(smbios))
      Entry(Level::Info, "System").text(framework_model->name).text(", ").dec(framework_model->expansion_card_bays).text(" expansion card bays");
    if (const hardware::valve::ModelInfo* valve_model = hardware::valve::identify(smbios)) {
      Entry e(Level::Info, "System");
      e.text(valve_model->name);
      if (valve_model->apu[0]) e.text(", ").text(valve_model->apu);
      if (valve_model->orientation == hardware::valve::PanelOrientation::RightUp)
        e.text(", ").dec(valve_model->panel_width).text("x").dec(valve_model->panel_height).text(" panel mounted right side up");
      // The built-in panel stands turned: upright whenever a driver runs it at its native (portrait) scan-out.
      static constexpr hardware::MonitorRotation kPanelRotation[] = {hardware::MonitorRotation::Rotate0, hardware::MonitorRotation::Rotate90,
                                                                     hardware::MonitorRotation::Rotate270, hardware::MonitorRotation::Rotate180};
      const uint32_t orientation = static_cast<uint32_t>(valve_model->orientation);
      if (orientation < 4 && valve_model->panel_width && valve_model->panel_height)
        monitors.set_panel_orientation(kPanelRotation[orientation], valve_model->panel_width, valve_model->panel_height);
    }
  } else {
    Entry(Level::Info, "System").text("no SMBIOS table: the machine's model is not known");
  }

  scheduling::Scheduler scheduler(cpu, shared_allocator);

  // From here on the OS is preemptively multithreaded on every core.
  if (kernel::start(cpu, shared_allocator)) {
    Entry(Level::Ok, "Kernel").text("preemptive threads on ").dec(kernel::core_count()).text(" cores");
    // NUMA: the SRAT puts each core in its node and the SLIT says how far apart the nodes are, so placement keeps a device's work near it.
    if (paging_ok) {
      hardware::AcpiTables numa_tables(st);
      if (numa_tables.initialize()) {
        const kernel::NumaSummary numa = kernel::apply_acpi_numa(numa_tables.find("SRAT"), numa_tables.find("SLIT"), numa_tables.find("APIC"));
        if (numa.cores) Entry(Level::Info, "Kernel").text("NUMA: ").dec(numa.cores).text(" core(s) in ").dec(numa.nodes).text(" node(s) (SRAT), ").dec(numa.distances).text(" distance(s) (SLIT)");
      }
    }
    // The virtio-gpu's commands finish with an interrupt now (the host takes milliseconds for some; a thread waiting for one need not look again and again).
    if (hardware::VirtioGpu* virtio = system_gpu.virtio_gpu()) {
      if (virtio->enable_interrupts()) {
        Entry(Level::Ok, "GPU").text("virtio-gpu commands complete by interrupt (MSI-X)");
#ifdef TCOS_SELFTESTS
        // Moving the interrupt by rewriting its MSI-X entry (what the scheduler's steering does): the next completion arrives on the other core,
        // then back here.
        if (kernel::core_count() > 1) {
          const uint32_t home = kernel::current_core(), other = kernel::choose_io_interrupt_core();
          uint32_t arrived[2] = {}, landed[2] = {};
          auto completes_on = [&](uint32_t core, uint32_t step) {
            const uint32_t before = virtio->interrupt_count();
            virtio->refresh_connectors();
            // Under KVM the command is often seen done (the driver looks before it sleeps) before the interrupt reaches the other core, which was
            // halted: wait for it rather than call it lost.
            for (uint32_t waited = 0; virtio->interrupt_count() == before && waited < 100; ++waited) kernel::sleep_ms(1);
            arrived[step] = virtio->interrupt_count() - before;
            landed[step] = virtio->last_interrupt_core();
            return arrived[step] != 0 && landed[step] == core;
          };
          const bool moved_away = other != home && virtio->move_interrupt(other);
          const bool away = moved_away && completes_on(other, 0);
          const bool moved_back = virtio->move_interrupt(home);
          const bool back = moved_back && completes_on(home, 1);
          Entry e(away && back ? Level::Ok : Level::Fault, "GPU");
          e.text("virtio-gpu interrupt moved to core ").dec(other).text(" and back by its MSI-X entry: ").text(away && back ? "ok" : "FAILED");
          if (!(away && back)) e.text(" (moved ").dec(moved_away).dec(moved_back).text(", interrupts ").dec(arrived[0]).text("/").dec(arrived[1]).text(" on cores ").dec(landed[0]).text("/").dec(landed[1]).text(")");
        }
#endif
      } else {
        Entry(Level::Info, "GPU").text("virtio-gpu has no usable interrupt; waiting for commands by polling");
      }
      // Contexts of their own type (Venus: the host's Vulkan driver, reached through /dev/dri/renderD128 and NtTcosVirtGpu).
      if (virtio->capsets() & ~uint64_t{0x6}) {
        Entry e(Level::Info, "GPU");
        e.text("virtio-gpu capsets ").hex(virtio->capsets()).text(virtio->has_context_init() ? ", context types" : ", no context types").text(virtio->has_blob() ? ", blobs" : ", no blobs");
        e.text(", host-visible window ").dec(virtio->host_visible_size() >> 20).text(" MiB");
        if (virtio->has_capset(hardware::virtio_gpu::kCapsetVenus)) e.text(virtio->has_context_init() && virtio->has_blob() && virtio->host_visible_size() ? ": Venus (host Vulkan) available" : ": Venus needs context types, blobs and a host-visible window (QEMU: venus=on,blob=on,hostmem=)");
      }
      // The render node (/dev/dri/renderD128, NtTcosVirtGpu): processes' own contexts on the device. As on Linux, only a device with 3D has one.
      if (virtio->has_3d()) {
        static graphics::virtgpu::VirtioVirtGpuHost render_node_host(*virtio);
        // (buffers a program drops are unmapped in the background: QEMU takes a tenth of a second over each, with the device answering nobody meanwhile)
        if (!render_node_host.start_retiring(shared_allocator)) Entry(Level::Warning, "GPU").text("virtio-gpu: no thread to unmap buffers in the background");
        graphics::virtgpu::set_system_host(&render_node_host);
        // (its PCI function in /sys: libdrm finds the device there, then opens the node; segment 0, as the firmware's tables give it)
        static process::RenderNodePci render_node_pci;
        render_node_pci.bus = virtio->pci_device().address.bus, render_node_pci.device = virtio->pci_device().address.device;
        render_node_pci.function = virtio->pci_device().address.function;
        for (uint16_t offset = 0; offset < sizeof(render_node_pci.config); offset += 4) {
          const uint32_t word = virtio->read_pci_config32(offset);
          for (uint32_t b = 0; b < 4; ++b) render_node_pci.config[offset + b] = static_cast<uint8_t>(word >> (8 * b));
        }
        process::set_render_node_pci(&render_node_pci);
        if (process::windowsabi::install_virtgpu_service(shared_allocator))
          process::win32k::register_process_exit_hook([](uint64_t pid) { process::windowsabi::virtgpu_process_exited(pid); });
      }
    }
    // The JIT's code memory, checked once the cores run: compile a small program, switch its pages to executable through the page tables, run it.
    if (paging_ok) {
      uint64_t jit_bytes = 0;
      const jit::SelfTestResult jit_result = jit::jit_self_test(shared_allocator, jit_code, &jit_bytes);
      Entry e(jit_result == jit::SelfTestResult::Passed ? Level::Ok : Level::Fault, "JIT");
      e.text("self test ").text(jit::self_test_result_name(jit_result));
      if (jit_result == jit::SelfTestResult::Passed) e.text(": ").dec(jit_bytes).text(" bytes of code run, ").text(jit_code.nx_enforced() ? "W^X enforced (NX)" : "no NX: W^X not enforced");
    }
#ifdef TCOS_SELFTESTS
    if (!run_kernel_demo(shared_allocator)) console::puts("  kernel self-check incomplete\n");
#endif
#ifdef TCOS_USERMODE_DEMO
    run_usermode_demo(shared_allocator);
#endif
  } else {
    Entry(Level::Fault, "Kernel").text("could not start threads");
  }

  // 2D and 3D rendering: the GPU's 3D engine where we can drive it, the software renderer otherwise.
#ifdef TCOS_INTEL_RENDER
  constexpr bool kIntelRender = true;    // the Gen9.5 render engine path (on by default; it has not run on real hardware, so its self-test decides: -DTCOS_INTEL_RENDER=OFF to keep the CPU renderer)
#else
  constexpr bool kIntelRender = false;
#endif
  graphics::SystemGraphics system_graphics(system_gpu, shared_allocator, true, kIntelRender);
  // Rendering and presenting on any GPU of the machine (see Graphics/GraphicsPool.hpp); the display GPU's graphics are the ones above.
  graphics::GraphicsPool graphics_pool(gpu_pool, system_graphics, shared_allocator);
  if (graphics_pool.count() > 1)
    Entry(Level::Info, "Graphics").dec(graphics_pool.count()).text(" GPUs, ").dec(graphics_pool.accelerated_count()).text(" with a 3D engine");
#ifdef TCOS_AMD_VEGAM
  // The Vega M's 3D node, made when the card is up (further down). Declared here so that it outlives the Direct3D kernel, whose adapter for the card draws with it.
  UniquePointer<graphics::RenderNode> vega_node;
#endif
  // The Strix Halo graphics engine's own 3D node (a Direct3D adapter when it passes), made when the engine is up; it outlives the Direct3D kernel too.
  UniquePointer<graphics::RenderNode> gfx11_node;
  // The kernel half of Direct3D (what a Windows program's D3D runtime reaches through the D3DKMT system calls): one adapter per GPU of the pool.
  dxgk::Kernel dxg_kernel(shared_allocator);
  uint32_t dxg_fallbacks = 0;
  graphics::DxgFallback dxg_why;
  // (a GPU without memory of its own shares half of the RAM, as Windows reports it)
  uint32_t dxg_adapters = graphics::register_dxg_adapters(dxg_kernel, graphics_pool, shared_allocator, &dxg_fallbacks, &dxg_why, ram.total_bytes() / 2);
  // The CPU renderer as an adapter of its own (Windows has its "WARP" one) next to the display GPU's, so the 3D test can draw on either and compare.
  if (system_graphics.accelerated() && dxg_kernel.add_adapter(system_graphics.software_device(), dxgk::AdapterConfig()) != dxgk::kInvalidIndex) ++dxg_adapters;
  dxgk::set_system_kernel(&dxg_kernel);
  // (each WebGL context is a Dxgkrnl kernel client with a reserved process id: its GL work is charged to the drawing thread)
  webgl::set_kernel_client_hooks(
      [](uint64_t* pid) {
        dxgk::Kernel* kernel = dxgk::system_kernel();
        return kernel && kernel->open_webgl_client(pid) == dxgk::status::kSuccess;
      },
      [](uint64_t pid) {
        if (dxgk::Kernel* kernel = dxgk::system_kernel()) kernel->close_process(pid);
      });
#ifdef TCOS_TRACE_SERVICE_FAILURES
  network::g_tcp_debug_log = [](const char* line) { console::puts(line); console::puts("\n"); };      // (and every TCP connection's state now and then)
#endif
  // A Direct3D command stream the kernel refuses loses its context (the program's device is removed, as a Windows TDR): which command, and where it was refused, goes
  // to the log - a program that does not check its device goes on drawing nothing.
  dxgk::set_stream_trace([](uint32_t op, uint32_t status, uint32_t commands_before, uint32_t line) {
    console::puts("direct3d stream refused: command ");
    console::put_dec(static_cast<int64_t>(op));
    console::puts(" after ");
    console::put_dec(static_cast<int64_t>(commands_before));
    console::puts(" commands, status ");
    console::put_hex(status);
    if (line >= 1000000) {      // (dxgk's kDeviceLineBase: the device's own reason - IGraphicsDevice::last_submit_failure, a line of its source)
      console::puts(" (the device's submit failed at its line ");
      console::put_dec(static_cast<int64_t>(line - 1000000));
    } else {
      console::puts(" (Adapter.cpp line ");
      console::put_dec(static_cast<int64_t>(line));
    }
    console::puts(")\n");
  });
  // (and a shader or pipeline it refuses: the program gets an error code, the log says which check)
  dxgk::set_pipeline_trace([](uint32_t status, uint32_t line) {
    console::puts("direct3d shader or pipeline refused: status ");
    console::put_hex(status);
    console::puts(line >= 2000000 ? " (D3d9Dxbc.cpp line " : " (Adapter.cpp line ");      // (dxgk's kDxbcLineBase: the shader compiler's own refusal)
    console::put_dec(static_cast<int64_t>(line >= 2000000 ? line - 2000000 : line));
    console::puts(")\n");
  });
  // (and the first few draws left out for a texture of another kind than the shader declares)
  dxgk::set_texture_kind_trace([](uint32_t unit, uint32_t declared, uint32_t bound, uint32_t layers) {
    static uint32_t said = 0;
    if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) >= 8) return;
    console::puts("direct3d draw left out: unit ");
    console::put_dec(static_cast<int64_t>(unit));
    console::puts(" declared kind ");
    console::put_dec(static_cast<int64_t>(declared));
    console::puts(", bound kind ");
    console::put_dec(static_cast<int64_t>(bound));
    console::puts(" of ");
    console::put_dec(static_cast<int64_t>(layers));
    console::puts(" layers\n");
  });
  process::win32k::install_dxg();      // (the NtGdiDdDDI* services of win32u.dll reach the kernel-mode Direct3D driver)
  // The system's fonts for DirectWrite (dwrite.dll reaches them with NtTcosFont); lives as long as the system does.
  static font::SystemFontService system_fonts(shared_allocator);
  process::windowsabi::set_font_service(&system_fonts);
  // Spelling and grammar checking for every kernel-mode application (proofing::service(), docs/Proofing.md); the user's own words are read
  // once the system volume is mounted.
  static proofing::ProofingService system_proofing(shared_allocator);
  if (system_proofing.start() == proofing::Status::Ok) {
    proofing::set_service(&system_proofing);
    String line(shared_allocator);
    if (line.assign("Proofing: en-US, ") && line.append_uint(system_proofing.word_count("en-US")) && line.append(" words\n")) console::debug_puts(line.view());
  } else {
    console::debug_puts("Proofing: the word list is damaged, spelling and grammar checking are off\n");
  }
  // The system's OpenGL, for every program (opengl32.dll and Linux's libEGL reach it through the kernel's D3DKMT services); a process's contexts and
  // surfaces go when it ends.
  static opengl::GlService system_gl(shared_allocator);
  opengl::install_gl_dxg(system_gl);
  media::install_windows_cabinet();      // (cabinet.dll's FDI reaches the cabinet reader with NtTcosCabinet)
  desktop::install_linux_builtin_shell();      // (the Linux tree's /bin/sh: launcher scripts run by the OS's own shell)
  webgl::set_accelerator_log([](const char* why, uint32_t stage, uint32_t line, StringView text) {
    if (stage == ~0u)
      Entry(Level::Info, "OpenGL").text("the device refused a program: ").text(why);
    else if (line == 0)
      Entry(Level::Info, "OpenGL").text("the device refused a program: ").text(why).text(" (stage ").dec(stage).text(")");
    else
      Entry(Level::Info, "OpenGL").text("the device refused a program: ").text(why).text(" (stage ").dec(stage).text(", line ").dec(line).text(")");
    if (!text.empty()) Entry(Level::Info, "OpenGL").text("  ").text(text);
  });
  webgl::set_fallback_log([](uint64_t pid, const char* reason) {
    Entry(Level::Info, "OpenGL").text("process ").dec(pid).text(": context moved to the CPU-renderer adapter because ").text(reason);
  });
  // (a desktop GL program's textures and buffers may take half of the machine's memory: a game's are far larger than a web page's)
  system_gl.set_memory_budget(ram.total_bytes() / 2);
  system_gl.set_report([](uint64_t pid, const webgl::GlContext::HardwareStats& stats, const char* what) {
    Entry(Level::Info, "OpenGL").text("process ").dec(pid).text(": ").text(what).dec(stats.gpu_draws).text(" draws on the GPU, ").dec(stats.cpu_draws).text(" on the CPU, ").dec(stats.gpu_clears).text(" framebuffer object clears on the GPU");
    for (const auto& r : stats.reasons)      // (a line each: a log entry has a length)
      if (r.why) Entry(Level::Info, "OpenGL").text("process ").dec(pid).text(": ").text(what).dec(r.count).text(" because of ").text(r.why);
  });
  // What each accelerated GPU really does with Direct3D 9 / 10 / 11 programs, against the CPU renderer (dxgk::run_conformance): the verdicts are in the log.
  // (on a thread with a real stack, like the OpenGL scenes below: the CPU renderer runs the scenes' shader programs, tens of KiB deep, and this function's own frame
  // leaves little of the firmware's boot stack. Past its end is the firmware's pool: a scene wrote over its protocol list, and the next firmware call faulted.)
  // (one adapter's scenes against the reference adapter's, a line each; also for the Strix Halo engine's adapter, made later in the boot)
  // (the scenes the adapter got wrong; kNotRun when it was not tested)
  constexpr uint32_t kNotRun = ~0u;
  auto dxg_conformance = [&](uint32_t i, uint32_t reference) -> uint32_t {
      dxgk::Adapter* a = dxg_kernel.adapter(i);
      if (!a || !a->caps().accelerated) return kNotRun;
      Entry(Level::Info, "Direct3D").text("conformance on ").text(a->caps().name);
      const uint32_t bad = dxgk::run_conformance(shared_allocator, dxg_kernel, i, reference, [](void*, const dxgk::SceneResult& r) {
        const bool wrong = r.verdict == dxgk::SceneVerdict::Differs || r.verdict == dxgk::SceneVerdict::Broken;
        Entry e(wrong ? Level::Warning : r.verdict == dxgk::SceneVerdict::Refused ? Level::Info : Level::Ok, "Direct3D");
        e.text(r.name).text(": ");
        switch (r.verdict) {
          case dxgk::SceneVerdict::Same: e.text("as the CPU renderer"); break;
          case dxgk::SceneVerdict::Differs: e.text("differs in ").dec(r.bad_pixels).text(" pixels, first at ").dec(r.first_bad % 32).text(",").dec(r.first_bad / 32).text(": ").hex(r.device_value).text(" instead of ").hex(r.reference_value); break;
          case dxgk::SceneVerdict::Refused: e.text("not supported (").text(r.step).text(")"); break;
          case dxgk::SceneVerdict::Broken: e.text("failed at ").text(r.step).text(", status ").hex(r.status); break;
        }
      }, nullptr);
      Entry(bad ? Level::Warning : Level::Ok, "Direct3D").dec(bad).text(" conformance scene(s) wrong");
      return bad;
  };
  if (dxg_adapters > 1) kernel::run_on_large_stack([&] {
    for (uint32_t i = 0; i + 1 < dxg_adapters; ++i) dxg_conformance(i, dxg_adapters - 1);
  });
  Entry(dxg_fallbacks ? Level::Warning : Level::Ok, "Direct3D").text("kernel mode driver: ").dec(dxg_adapters).text(" adapter(s)");
  if (dxg_fallbacks) Entry(Level::Warning, "Direct3D").dec(dxg_fallbacks).text(" GPU(s) failed the Direct3D self-test and use the CPU renderer");
  if (dxg_fallbacks)
    Entry(Level::Warning, "Direct3D").text("self-test: ").text(dxg_why.picture_wrong ? "the picture is wrong" : dxg_why.step).text(" status ").hex(static_cast<uint32_t>(dxg_why.status));
  // The GL work goes through a Dxgkrnl adapter (DxgAccelerator, docs/OpenGLOnDxgkrnl.md): the display GPU's when it has one, else the CPU-renderer adapter.
  UniquePointer<graphics::DxgAccelerator> dxg_accelerator;
  webgl::IAccelerator* installed_accelerator = nullptr;
  {
    uint32_t chosen = dxgk::kInvalidIndex;
    for (uint32_t i = 0; i < dxg_kernel.adapter_count(); ++i) {
      dxgk::Adapter* a = dxg_kernel.adapter(i);
      if (!a) continue;
      if (&a->device() == &system_graphics.device()) { chosen = i; break; }
      if (chosen == dxgk::kInvalidIndex) chosen = i;
    }
    if (chosen != dxgk::kInvalidIndex) {
      dxg_accelerator = UniquePointer<graphics::DxgAccelerator>::make(shared_allocator, dxg_kernel, chosen, shared_allocator);
      if (dxg_accelerator && dxg_accelerator->ok()) installed_accelerator = dxg_accelerator.get();
      else dxg_accelerator.reset();
    }
    if (installed_accelerator) webgl::set_accelerator(installed_accelerator);
  }
  // What the GL contexts' hardware path (GLSL -> TGSI) draws on this GPU, against their CPU rasterizer (webgl::run_accel_conformance): the verdicts are in the log.
  if (installed_accelerator) kernel::run_on_large_stack([&] {
    const uint32_t wrong = webgl::run_accel_conformance(shared_allocator, *installed_accelerator, [](void*, const webgl::AccelSceneResult& r) {
      const bool bad = r.verdict == webgl::AccelVerdict::Differs || r.verdict == webgl::AccelVerdict::Broken;
      Entry e(bad ? Level::Warning : r.verdict == webgl::AccelVerdict::NotTaken ? Level::Info : Level::Ok, "OpenGL");
      e.text(r.name).text(": ");
      switch (r.verdict) {
        case webgl::AccelVerdict::Same: e.text("as the CPU renderer"); break;
        case webgl::AccelVerdict::Differs:
          e.text("differs in ").dec(r.bad_channels).text(" channels, first at ").dec(r.first_x).text(",").dec(r.first_y).text(" channel ").dec(r.first_channel).text(": ").dec(r.device_value)
              .text(" instead of ").dec(r.cpu_value);
          break;
        case webgl::AccelVerdict::NotTaken: e.text("drawn on the CPU (").text(r.why ? r.why : "?").text(")"); break;
        case webgl::AccelVerdict::Broken: e.text("failed"); break;
      }
    }, nullptr);
    Entry(wrong ? Level::Warning : Level::Ok, "OpenGL").dec(wrong).text(" of ").dec(webgl::accel_scene_count()).text(" GPU conformance scene(s) wrong");
  });
  if (gpu) {
    graphics::IRenderer2D* renderer = system_graphics.renderer_2d();
    if (!renderer) {
      Entry(Level::Fault, "Graphics").text("no memory for a 2D renderer");
    } else {
      Entry(Level::Ok, "Graphics").text("3D: ").text(system_graphics.device().info().name)
          .text(system_graphics.accelerated() ? " (GPU accelerated)" : " (software)").text(", WebGL/WebGPU: ").text(system_graphics.accelerated() ? "GPU accelerated, CPU for what the GPU cannot draw" : "software").text(", 2D: ").text(renderer->name())
          .text(renderer->accelerated() ? " (GPU accelerated)" : " (software)");
      if (system_graphics.accelerated()) {
        const int groups = check_2d_groups(system_graphics.device(), shared_allocator);
        Entry(groups > 0 ? Level::Ok : groups == 0 ? Level::Warning : Level::Info, "Graphics").text("2D offscreen groups: ").text(groups > 3 ? "ok (opacity, composite, blur and colour filters, rounded and mask clips, drop shadows)" : groups > 2 ? "ok (opacity, composite, blur and colour filters, rounded and mask clips)" : groups > 1 ? "ok (opacity, composite, blur and colour filters; clips approximated)" : groups > 0 ? "ok (opacity, composite; no filters on this device)" : groups == 0 ? "WRONG on this device" : "not supported by this device");
      }
      if (system_graphics.accelerated()) {
        const int fills = check_2d_fills(system_graphics.device(), shared_allocator);
        Entry(fills > 0 ? Level::Ok : Level::Warning, "Graphics").text("2D tiled pictures and conic gradients: ").text(fills > 0 ? "ok" : "WRONG on this device");
      }
      if (system_graphics.accelerated()) {
        const int glyphs = check_2d_glyphs(system_graphics.device(), shared_allocator);
        Entry(glyphs > 0 ? Level::Ok : glyphs == 0 ? Level::Warning : Level::Info, "Graphics").text("2D glyph atlas: ").text(glyphs > 0 ? "ok (kept on the GPU, tinted by the GPU)" : glyphs == 0 ? "WRONG on this device" : "not supported by this device");
      }
      if (!system_graphics.accelerated())
        Entry(system_gpu.virtio_gpu() || system_gpu.vmware_gpu() ? Level::Warning : Level::Info, "Graphics").text("no 3D acceleration: ").text(system_graphics.software_reason());
    }
  }

  // USB comes after the allocator: the xHCI driver needs DMA-able memory.
  hardware::UsbBus usb(pci, shared_allocator, st);
  usb.initialize();
  Entry(Level::Ok, "USB").dec(usb.controller_count()).text(" controllers, ").dec(usb.device_count()).text(" devices");
  for (uint32_t c = 0; c < usb.controller_count(); ++c) {
    const char* failure = usb.controller_failure(c);
    const hardware::PciAddress at = usb.controller_address(c);
    if (failure) Entry(Level::Warning, "USB").text("controller at PCI ").hex(at.bus).text(":").hex(at.device).text(".").dec(at.function).text(": ").text(failure);
  }
  for (uint32_t c = 0; c < usb.controller_count(); ++c) {
    for (uint32_t p = 0; p < usb.port_count(c); ++p) {
      hardware::UsbDeviceDescriptor d;
      if (!usb.device_descriptor(c, p, &d)) continue;
      Entry(Level::Info, "USB").text("port ").dec(p).text(": device ").hex(d.vendor_id).text(":").hex(d.product_id).text(" class ").hex(d.device_class);
    }
  }

  Entry(Level::Info, "Allocator").size(allocator.free_bytes()).text(" free");

#ifdef TCOS_SELFTESTS
  DemoState demo{&cpu, 0, 0};
  for (int i = 0; i < 8; ++i) scheduler.submit(demo_task, &demo);
  scheduler.run();
  console::puts("Scheduler finished tasks: ");
  console::put_hex(demo.done);
  console::puts(", core mask: ");
  console::put_hex(demo.cores_used);
  console::puts("\n");
#endif

  // Neural processing unit: a hardware one if the machine has a known NPU,
  // otherwise matrix maths spread over the CPU cores by the scheduler.
  hardware::SystemNeuralProcessingUnit system_npu(pci, cpu, scheduler);
  system_npu.set_allocator(shared_allocator);   // where the CPU unit keeps quantized convolutions (INeuralProcessingUnit::keep_convolution)
  system_npu.probe_registers(pci, paging_ok ? &register_mapper : nullptr);  // Intel NPU: read the fuses (nothing is powered up)
  hardware::INeuralProcessingUnit& npu = system_npu.npu();
  Entry(Level::Ok, "NPU").text(npu.name()).text(", ").dec(npu.compute_units()).text(" compute units; ").text(system_npu.description());
  // An AMD Zen machine: which Ryzen SoC it is and the graphics, display, video and NPU blocks that come with it (from the CPU model and the PCI bus).
  if (system_cpu.amd() && hardware::amd_zen_core(system_cpu.family(), system_cpu.model()) != hardware::AmdZenCore::Unknown) {
    FixedString<256> platform;
    hardware::amd_ryzen_describe(hardware::amd_ryzen_identify_machine(system_cpu.family(), system_cpu.model(), pci), platform);
    Entry(Level::Ok, "Platform").text(platform.c_str());
  }
  // The chipset (Intel PCH or AMD FCH and Promontory): what it is, what it carries, how the firmware left its flash and management engine, and the
  // memory modules its SMBus can see.
  hardware::SystemChipset system_chipset(cpu);
  {
    hardware::ChipsetCpu chipset_cpu;
    chipset_cpu.vendor = system_cpu.intel() ? hardware::ChipsetVendor::Intel : system_cpu.amd() ? hardware::ChipsetVendor::Amd : hardware::ChipsetVendor::Unknown;
    chipset_cpu.family = system_cpu.family();
    chipset_cpu.model = system_cpu.model();
    chipset_cpu.stepping = system_cpu.stepping();
    system_chipset.probe(chipset_cpu, pci, paging_ok ? &register_mapper : nullptr);
    if (const hardware::IChipset* chipset = system_chipset.chipset()) {
      FixedString<256> line;
      chipset->summarize(line);
      Entry(Level::Ok, "Chipset").text(line.c_str());
      chipset->inventory().summarize(line);
      Entry(Level::Info, "Chipset").text("functions: ").text(line.c_str());
      const hardware::ChipsetSmbus smbus = chipset->smbus();
      if (smbus.usable) Entry(Level::Info, "Chipset").text("SMBus host at I/O ").hex(smbus.io_base);
      else Entry(Level::Info, "Chipset").text("SMBus: ").text(smbus.reason);
      if (const hardware::IntelPchChipset* intel = system_chipset.intel()) {
        const hardware::IntelBiosProtection& bios = intel->bios_protection();
        if (bios.emulated) {
          Entry(Level::Info, "Chipset").text("BIOS flash: guarded by the virtual machine (its emulated hub has no flash lock)");
        } else if (bios.known) {
          Entry(bios.locked() ? Level::Info : Level::Warning, "Chipset")
              .text("BIOS flash ")
              .text(bios.write_enable ? "writable" : bios.lock_enable ? "locked" : "write-protected but not locked")
              .text(bios.smm_protect ? ", SMM-only writes" : "");
        }
        const hardware::IntelMeStatus& me = intel->me();
        if (me.present) {
          Entry(Level::Info, "Chipset")
              .text("management engine ")
              .text(hardware::intel_me_working_state_name(me.working_state()))
              .text(", ")
              .text(hardware::intel_me_operation_mode_name(me.operation_mode()))
              .text(me.manufacturing_mode() ? " (manufacturing mode)" : "");
        }
      }
      // Temperatures, the watchdog and (AMD) the fabric.
      auto temperature = [](Entry& e, int32_t mc) -> Entry& {
        if (mc < 0) {
          e.text("-");
          mc = -mc;
        }
        return e.dec(static_cast<uint64_t>(mc / 1000)).text(".").dec(static_cast<uint64_t>(mc % 1000 / 100)).text(" C");
      };
      if (hardware::IntelPchThermal* sensor = system_chipset.pch_thermal()) {
        int32_t mc = 0;
        if (sensor->read(&mc)) {
          Entry e(Level::Info, "Chipset");
          temperature(e.text("PCH temperature "), mc);
          const hardware::ThermalLimits limits = sensor->limits();
          if (limits.critical_mc > 0) temperature(e.text(", critical "), limits.critical_mc);
        } else {
          Entry(Level::Info, "Chipset").text("PCH thermal sensor left off by the firmware");
        }
      }
      const hardware::WatchdogReport& watchdog = system_chipset.watchdog_report();
      if (watchdog.present) {
        Entry e(watchdog.caused_last_reset ? Level::Warning : Level::Info, "Chipset");
        e.text("TCO watchdog v").dec(watchdog.kind == hardware::IntelTcoKind::Version6 ? 6 : 4).text(", timeout ").dec(watchdog.timeout_seconds).text(" s");
        if (watchdog.was_running) e.text(watchdog.stopped ? "; was running, halted" : "; running and could not be halted");
        if (watchdog.caused_last_reset) e.text("; the last reset was this watchdog");
      } else if (const hardware::IntelPchChipset* intel = system_chipset.intel()) {
        Entry(Level::Info, "Chipset").text("TCO watchdog: ").text(intel->tco().reason);
      }
      // AMD: read the nodes under their lock, print after (the lock keeps interrupts off).
      struct AmdNodeReport {
        uint32_t nodes = 0, roots = 0;
        hardware::AmdDataFabricInfo fabric;
        hardware::AmdTemperatures temperatures[hardware::AmdNodes::kMaxNodes];
      };
      AmdNodeReport amd_report;
      system_chipset.with_amd_nodes([&](const hardware::AmdNodes& nodes) {
        amd_report.nodes = nodes.node_count();
        amd_report.roots = nodes.root_count();
        if (!amd_report.nodes) return;
        amd_report.fabric = nodes.data_fabric();
        for (uint32_t node = 0; node < amd_report.nodes && node < hardware::AmdNodes::kMaxNodes; ++node) amd_report.temperatures[node] = nodes.temperatures(node);
      });
      if (amd_report.nodes) {
        {
          Entry e(Level::Info, "Chipset");
          e.text("AMD: ").dec(amd_report.nodes).text(amd_report.nodes == 1 ? " node, " : " nodes, ").dec(amd_report.roots).text(" root complexes, ");
          e.text(hardware::amd_data_fabric_revision_name(amd_report.fabric.revision));
          if (amd_report.fabric.block_instances) e.text(" with ").dec(amd_report.fabric.block_instances).text(" fabric blocks");
          if (amd_report.fabric.dram_hole) e.text("; DRAM hole at ").hex(amd_report.fabric.dram_hole_base);
        }
        for (uint32_t node = 0; node < amd_report.nodes && node < hardware::AmdNodes::kMaxNodes; ++node) {
          const hardware::AmdTemperatures& t = amd_report.temperatures[node];
          if (!t.tctl_valid) continue;
          Entry n(Level::Info, "Chipset");
          temperature(n.text("node ").dec(node).text(": Tctl "), t.tctl_mc);
          for (uint32_t c = 0; c < t.ccd_count; ++c) temperature(n.text(", CCD").dec(t.ccd_index[c]).text(" "), t.ccd_mc[c]);
        }
      }
      hardware::MemoryModuleSlot modules[8];
      const char* reason = nullptr;
      const uint32_t module_count = system_chipset.read_memory_modules(ArrayView<hardware::MemoryModuleSlot>(modules, 8), &reason);
      for (uint32_t m = 0; m < module_count; ++m) {
        FixedString<128> description;
        hardware::spd_describe(modules[m].module, description);
        Entry(Level::Ok, "Memory").text("module at SMBus 0x").hex2(static_cast<uint8_t>(0x50 + modules[m].slot)).text(": ").text(description.c_str());
      }
      if (module_count == 0) Entry(Level::Info, "Memory").text("no module SPD read over the SMBus").text(reason ? ": " : "").text(reason ? reason : "");
    } else {
      Entry(Level::Info, "Chipset").text("no Intel or AMD chipset on the PCI bus");
    }
  }
#ifdef TCOS_SELFTESTS
  if (!run_npu_demo(npu, shared_allocator)) console::puts("NPU self-check failed\n");

  console::puts("Smart pointers and value types:\n");
  if (!run_utility_demo(allocator, scheduler)) console::puts("utility self-check failed\n");

  console::puts("Concurrent containers:\n");
  if (!run_concurrent_demo(allocator, shared_allocator, cpu, scheduler)) console::puts("concurrent self-check failed\n");
#endif

  // Network interfaces: native drivers where we have them, the firmware's driver otherwise.
  hardware::SystemNetworkInterfaces network(pci, shared_allocator, st);
  network.set_register_mapper(paging_ok ? &register_mapper : nullptr);
  network.set_usb(&usb);
  network.initialize();
  if (network.count() == 0) Entry(Level::Info, "Network").text("no interfaces");
  for (uint32_t i = 0; i < network.count(); ++i) {
    hardware::INetworkInterface& nic = *network.at(i);
    const hardware::MacAddress mac = nic.mac_address();
    Entry e(nic.link_up() ? Level::Ok : Level::Warning, "Network");
    e.text(nic.name()).text(" ");
    for (int b = 0; b < 6; ++b) e.hex2(mac.bytes[b]).text(b < 5 ? ":" : "");
    e.text(nic.link_up() ? ", link up" : ", link DOWN (no cable?)");
    if (nic.link_speed_mbps()) e.text(", ").dec(nic.link_speed_mbps()).text(" Mb/s");
#ifdef TCOS_SELFTESTS
    run_network_probe(nic, st);
#endif
  }

  // The network stack proper: IPv4 (ARP, ICMP), UDP, TCP, DHCP and DNS - one stack per
  // network interface, timed by a clock calibrated against the firmware's timer.
  hardware::TscClock clock(cpu, st);
  network::NetworkStackSet stacks(clock, shared_allocator);
  process::SocketManager sockets(stacks);  // Windows sockets (ws2_32.dll) over the stacks above; wired in once at least one interface exists, below
  const bool clock_ok = clock.initialize();
  if (!clock_ok) Entry(Level::Warning, "Clock").text("could not calibrate the timer; networking is off");

  // Video codecs: a device per GPU video engine found (not driven yet: its sessions run on the CPU) and the software codec.
  hardware::SystemVideoCodecs video_codecs(pci, shared_allocator);
#ifdef TCOS_AMD_VEGAM
  UniquePointer<hardware::AmdVegaM> vega_m;   // the Radeon RX Vega M's memory controller, engines and display (below)
  UniquePointer<hardware::PciMsi> vega_msi;   // its MSI, when the machine delivers it
  int32_t vega_io_device = -1;
  uint8_t vega_lit_crtc[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};   // the CRTC light_up() put each hot plug pin's output on (0xFF: none)
  bool vega_msi_working = false;              // the interrupt arrived in the self-test: the desktop loop looks at the ring only when one comes
#endif
#ifdef TCOS_AMD_UVD
  video_codecs.set_amd_uvd6(true);   // the Radeon RX Vega M's UVD 6 engine, and its encoder: each is used only if its self-test passes (neither has run on a real card)
  video_codecs.set_amd_vce3(true);
#endif
  struct PciBarSizer final : hardware::IBarSizer {
    hardware::IPciBus& bus;
    explicit PciBarSizer(hardware::IPciBus& b) : bus(b) {}
    bool bar_size(hardware::PciAddress address, uint8_t index, uint64_t* size) override {
      hardware::PciBarInfo info;
      if (!hardware::pci_read_bar(bus, address, index, &info) || !info.valid || info.io) return false;
      *size = info.size;
      return true;
    }
  } bar_sizer(pci);
  video_codecs.set_bar_sizer(paging_ok ? &bar_sizer : nullptr);  // AMD GPUs: read the IP discovery table at the end of video memory
  video_codecs.set_mmio(paging_ok ? &register_mapper : nullptr);  // Intel GPUs: look at the video boxes (sessions still run on the CPU)
  video_codecs.initialize();
  // A SOC21 Radeon (RDNA 3, 3.5): what its firmware left running, for the graphics bring-up (read only).
  if (const hardware::AmdSoc21State soc = video_codecs.probe_amd_soc21(); soc.valid) {
    auto version = [](Entry& e, const char* name, const hardware::AmdIpVersion& v) { e.text(name).dec(v.major).text(".").dec(v.minor).text(".").dec(v.revision); };
    auto reg = [](Entry& e, const char* name, const hardware::AmdSoc21Register& r) {
      e.text(" ").text(name).text("=");
      if (r.read) e.hex(r.value);
      else e.text("-");
    };
    {
      Entry e(Level::Info, "GPU");
      version(e, "blocks: GC ", soc.gc), version(e, ", PSP ", soc.psp), version(e, ", SMU ", soc.smu), version(e, ", SDMA ", soc.sdma);
      version(e, ", IH ", soc.ih), version(e, ", MMHUB ", soc.mmhub), version(e, ", DCN ", soc.dcn), version(e, ", NBIO ", soc.nbio);
    }
    {
      Entry e(Level::Info, "GPU");
      e.text("firmware:");
      reg(e, "PSP64", soc.psp_c2pmsg_64), reg(e, "PSP81", soc.psp_c2pmsg_81), reg(e, "PSP35", soc.psp_c2pmsg_35), reg(e, "SMU90", soc.smu_c2pmsg_90);
      reg(e, "FB", soc.fb_location_base), reg(e, "-", soc.fb_location_top), reg(e, "FBOFF", soc.fb_offset);
      reg(e, "AGP", soc.agp_base), reg(e, "BOT", soc.agp_bottom), reg(e, "TOP", soc.agp_top);
    }
    {
      Entry e(Level::Info, "GPU");
      e.text("engines:");
      reg(e, "GRBM", soc.grbm_status), reg(e, "GRBM2", soc.grbm_status2), reg(e, "CP", soc.cp_stat), reg(e, "ME", soc.cp_me_cntl);
      reg(e, "MEC", soc.cp_mec_rs64_cntl), reg(e, "MES", soc.cp_mes_cntl), reg(e, "RLC", soc.rlc_cntl), reg(e, "RLCST", soc.rlc_stat);
    }
    {
      Entry e(Level::Info, "GPU");
      e.text("engines:");
      reg(e, "IMU", soc.imu_core_ctrl), reg(e, "SDMA", soc.sdma0_f32_cntl), reg(e, "SDMARB", soc.sdma0_queue0_rb_cntl), reg(e, "IH", soc.ih_rb_cntl);
    }
  }
  for (uint32_t i = 0; i < video_codecs.count(); ++i) {
    hardware::IVideoCodecDevice& codec_device = *video_codecs.at(i);
    const hardware::VideoCodecInfo& info = codec_device.info();
    Entry e(Level::Ok, "Video");
    e.text(codec_device.name()).text(": ");
    bool first = true;
    for (uint32_t c = 0; c < hardware::kVideoCodecCount; ++c) {
      const hardware::VideoCodec codec = static_cast<hardware::VideoCodec>(c);
      if (!codec_device.can_decode(codec) && !codec_device.can_encode(codec)) continue;
      e.text(first ? "" : ", ").text(hardware::codec_name(codec)).text(codec_device.can_decode(codec) ? (codec_device.can_encode(codec) ? " dec/enc" : " dec") : " enc");
      first = false;
    }
    if (info.hardware_engine && !info.accelerated) e.text(" (engine present, not driven yet)");
    if (codec_device.engine_summary()[0]) Entry(Level::Info, "Video").text("  ").text(codec_device.engine_summary());
    // The engine probe may have read how much video memory the card has: give it to the display device of the same PCI function, for the computer manager.
    hardware::PciAddress engine_gpu{}, display_gpu{};
    if (gpu && codec_device.gpu_memory_bytes() && codec_device.gpu_location(&engine_gpu) && gpu->pci_location(&display_gpu) &&
        engine_gpu.bus == display_gpu.bus && engine_gpu.device == display_gpu.device && engine_gpu.function == display_gpu.function)
      gpu->set_video_memory_total(codec_device.gpu_memory_bytes());
  }

  // Picture, sound and video files: software codecs for every format, JPEG handed to a video engine first when one really accelerates it.
  {
    const media::MediaCodecs media_codecs(&video_codecs);
    Entry images(Level::Ok, "Media");
    images.text("images:");
    for (uint8_t f = 1; f <= static_cast<uint8_t>(media::ImageFormat::Webp); ++f) images.text(" ").text(media::image_format_name(static_cast<media::ImageFormat>(f)));
    Entry sounds(Level::Ok, "Media");
    sounds.text("sound:");
    for (uint8_t f = 1; f <= static_cast<uint8_t>(media::AudioFileFormat::Midi); ++f) sounds.text(" ").text(media::audio_format_name(static_cast<media::AudioFileFormat>(f)));
    Entry movies(Level::Ok, "Media");
    movies.text("video: AVI (Motion JPEG, raw, H.264), MP4/MOV (H.264), GIF, APNG, Y4M; JPEG on ").text(media_codecs.jpeg_accelerated() ? "a video engine, else the CPU" : "the CPU");
  }

  // Audio outputs: native drivers (HD Audio, AC'97, virtio-sound), or a silent software device.
  hardware::SystemAudioDevices audio(pci, clock, shared_allocator, st, &usb);
  audio.initialize();
  // A discrete GPU's HD-audio controller suspends itself after 5 s without sound and tells the GPU manager, which may then cut the GPU's power;
  // the first sound brings the power back before the controller is touched.
  hardware::GpuFunctionPowerBridge gpu_audio_power(gpu_pool.manager());
  for (uint32_t i = 0; i < gpu_pool.count(); ++i)
    for (uint32_t k = 0; k < gpu_pool.manager().companion_count(i); ++k)
      if (audio.attach_power_observer(gpu_pool.manager().companion(i, k), &gpu_audio_power))
        Entry(Level::Info, "Audio").text("the HD audio of GPU ").dec(i).text(" sleeps when silent, so the GPU can lose its power");
  for (uint32_t i = 0; i < audio.count(); ++i) {
    hardware::IAudioDevice& device = *audio.at(i);
    if (audio.is_hardware(i)) {
      Entry(Level::Ok, "Audio").text(device.name()).text(", ").dec(hardware::kAudioSampleRate).text(" Hz 16-bit stereo");
    } else {
      Entry(Level::Info, "Audio").text("no sound hardware found; ").text(device.name());
    }
#ifdef TCOS_SELFTESTS
    if (!run_audio_demo(device)) console::puts("  audio self-check failed\n");
#endif
  }

  // The sound server: the first device belongs to the mixer, which every program's audio goes through.
  UniquePointer<audio::AudioMixer> mixer;
  if (audio.count() > 0) {
    mixer = UniquePointer<audio::AudioMixer>::make(shared_allocator, audio.share(0), shared_allocator);
    if (mixer && mixer->initialize() && mixer->start_service()) {
      Entry(Level::Ok, "Audio").text("mixer running (up to ").dec(audio::AudioMixer::kMaxStreams).text(" streams)");
#ifdef TCOS_SELFTESTS
      if (!run_mixer_demo(*mixer)) console::puts("  mixer self-check failed\n");
#endif
    } else {
      Entry(Level::Warning, "Audio").text("could not start the mixer");
      mixer.reset();
    }
  }

  // The recording side: the first device with an input, shared by every program through the capture hub. The hub exists without one too:
  // a USB microphone plugged in later is taken up by the audio router below.
  UniquePointer<audio::AudioCaptureHub> capture_hub = UniquePointer<audio::AudioCaptureHub>::make(shared_allocator, shared_allocator);
  if (capture_hub && capture_hub->initialize()) {
    for (uint32_t i = 0; i < audio.count(); ++i) {
      hardware::IAudioCapture* input = audio.at(i)->capture();
      if (!input) continue;
      capture_hub->set_source(input, audio.share(i));
      Entry(Level::Ok, "Audio").text("capture running: ").text(input->name());
      break;
    }
    if (capture_hub->start_service()) {
#ifdef TCOS_SELFTESTS
      if (capture_hub->source() && !run_capture_demo(*capture_hub)) console::puts("  capture self-check failed\n");
#endif
    } else {
      Entry(Level::Warning, "Audio").text("could not start capture");
      capture_hub.reset();
    }
  } else {
    Entry(Level::Warning, "Audio").text("could not start capture");
    capture_hub.reset();
  }
  if (!capture_hub || !capture_hub->source()) Entry(Level::Info, "Audio").text("no audio input");

  // USB audio devices come and go: the router keeps the mixer and the capture hub pointed at the right ones.
  audio::AudioRouter audio_router(audio, mixer.get(), capture_hub.get());
  audio_router.set_notifier([](void*, StringView text) {
    console::debug_puts(text);
    console::debug_puts("\n");
  }, nullptr);
  if (!audio_router.start_service()) Entry(Level::Warning, "Audio").text("could not start audio hot-plug polling; USB audio devices plugged in later are not seen");

  // Cameras: USB video class devices. They are only found here; a program starts one and reads its pictures.
  hardware::SystemCameras cameras(usb, shared_allocator);
  cameras.initialize();
  for (uint32_t i = 0; i < cameras.count(); ++i) Entry(Level::Ok, "Camera").text(cameras.at(i)->name()).text(", ").dec(cameras.at(i)->mode_count()).text(" modes");
  if (cameras.count() == 0) Entry(Level::Info, "Camera").text("no camera");
  // The service pumps the cameras that stream and notices cameras plugged in or pulled out later.
  if (!cameras.start_service([](void*, StringView text) {
        console::debug_puts("Camera: ");
        console::debug_puts(text);
        console::debug_puts("\n");
      }, nullptr))
    Entry(Level::Warning, "Camera").text("could not start the camera service; USB cameras plugged in later are not seen");

  // Serial ports: the legacy COM ports that answer. They are only found here; a program opens one with the framing it wants. The service
  // moves the bytes between the ports and their queues.
  hardware::X86SerialPortIo serial_io;
  hardware::SystemSerialPorts serial_ports(serial_io, shared_allocator);
  serial_ports.initialize();
  for (uint32_t i = 0; i < serial_ports.count(); ++i) Entry(Level::Ok, "Serial").text(serial_ports.at(i)->name());
  // USB serial ports (CDC-ACM: microcontroller boards, modems, the Framework Laptop 16's LED matrix), those plugged in later too.
  hardware::UsbSerialPorts usb_serial(&usb, serial_ports, shared_allocator);
  usb_serial.set_notifier([](void*, StringView text) {
    console::debug_puts("Serial: ");
    console::debug_puts(text);
    console::debug_puts("\n");
  }, nullptr);
  const uint32_t usb_serial_count = usb_serial.initialize();
  if (usb_serial_count) Entry(Level::Ok, "Serial").dec(usb_serial_count).text(" USB serial port(s)");
  if (serial_ports.count() == 0 && usb_serial_count == 0) Entry(Level::Info, "Serial").text("no serial port yet");
  if (!serial_ports.start_service()) Entry(Level::Warning, "Serial").text("could not start the serial service; ports do not move bytes");
  if (!usb_serial.start_service()) Entry(Level::Warning, "Serial").text("could not watch for USB serial ports plugged in later");
  // Parallel ports: the legacy LPT ports that answer (SPP: compatibility mode out, IEEE 1284 nibble mode in). The service hands queued bytes
  // to the peripherals.
  hardware::KernelParallelPortTiming parallel_timing;
  hardware::SystemParallelPorts parallel_ports(serial_io, parallel_timing, shared_allocator);
  parallel_ports.initialize();
  for (uint32_t i = 0; i < parallel_ports.count(); ++i) Entry(Level::Ok, "Parallel").text(parallel_ports.at(i)->name());
  if (parallel_ports.count() == 0) Entry(Level::Info, "Parallel").text("no parallel port");
  if (!parallel_ports.start_service()) Entry(Level::Warning, "Parallel").text("could not start the parallel service; ports do not move bytes");
#ifdef TCOS_SELFTESTS
  // Self-check: a line through LPT1 (QEMU's -parallel file:<path> backend shows what arrived), moved by the service.
  if (SharedPointer<hardware::IParallelPort> lpt = parallel_ports.share(0); lpt && lpt->open()) {
    static constexpr char kLine[] = "TheoryCraftOS parallel port self-check\r\n";
    const uint32_t queued = lpt->write(text_bytes(kLine));
    for (uint32_t waited = 0; lpt->transmit_pending() && waited < 500; ++waited) kernel::sleep_ms(1);
    const hardware::ParallelStatistics stats = lpt->statistics();
    const bool sent = queued == sizeof(kLine) - 1 && !lpt->transmit_pending();
    Entry(sent ? Level::Ok : Level::Warning, "Parallel").text(sent ? "self-check sent " : "self-check incomplete: sent ").dec(stats.bytes_sent)
        .text(" bytes, ").dec(stats.timeouts).text(" timeouts, status ").hex(lpt->status());
    lpt->close();
  }
#endif
#ifdef TCOS_SELFTESTS
  UniquePointer<NetworkStackDemo> stack_demo;
  if (clock_ok && !run_async_demo(clock, shared_allocator)) console::puts("  async self-check incomplete\n");
#endif
  if (network.count() > 0 && clock_ok) {
    for (uint32_t i = 0; i < network.count(); ++i) {
      hardware::INetworkInterface& nic = *network.at(i);
      if (!stacks.add(nic)) {
        Entry(Level::Warning, "Network").text("could not start a network stack on interface ").dec(i);
        continue;
      }
      // (stacks.add() asked for interrupts: an interface that has them wakes the network thread instead of being polled)
      const hardware::NetworkOffloads offloads = nic.offloads();
      Entry e(Level::Info, "Network");
      e.text("  ").text(nic.name());
      if (!nic.interrupts_enabled()) e.text(": polled");
      else if (offloads.receive_queues > 1) e.text(": interrupts (MSI-X, ").dec(offloads.receive_queues).text(" receive queues with RSS)");
      else e.text(": interrupts (MSI)");
      e.text(offloads.receive_checksums || offloads.transmit_checksums ? ", checksum offload" : "").text(offloads.max_segmentation_bytes ? ", TSO" : "");
    }
    if (stacks.count() > 0) {
      stacks.start_service();  // one thread keeps every stack polled
      network::set_system_network_stacks(&stacks);
      hardware_test.set_screen(gpu, shared_allocator);
      if (!hardware_test.start_network(stacks, g_image_base, g_image_base + g_image_size)) Entry(Level::Warning, "Hardware test").text("the log's thread could not be started");
      process::set_system_sockets(&sockets);  // Windows sockets (ws2_32.dll): see src/Process/Sockets.hpp
#ifndef TCOS_SELFTESTS
      stacks.start_dhcp();     // (the network self-check does this itself)
#endif
      Entry(Level::Ok, "Network").text("stacks running on ").dec(stacks.count()).text(" interfaces (DHCP started)");
#ifdef TCOS_SELFTESTS
      stack_demo = UniquePointer<NetworkStackDemo>::make(shared_allocator, stacks, shared_allocator);
      if (stack_demo && !stack_demo->start()) console::puts("  network stack self-check incomplete\n");
#endif
    }
  }

  // Storage devices: native drivers where we have them, the firmware's driver otherwise.
  hardware::SystemStorageDevices storage(pci, &usb, shared_allocator, st);
  storage.initialize();
  if (storage.count() == 0) Entry(Level::Info, "Storage").text("no devices");
  for (uint32_t i = 0; i < storage.count(); ++i) {
    const hardware::StorageInfo info = storage.at(i)->info();
    Entry e(Level::Ok, "Storage");
    e.text(storage.at(i)->name()).text(" ").text(info.model[0] ? info.model : "(no model)").text(", ")
        .size(info.block_count * info.block_size);
    if (info.read_only) e.text(", read-only");
    if (info.removable) e.text(", removable");
  }
#ifdef TCOS_SDCARD
  // The SD card slot of a Realtek card reader: a card put in is a removable storage device like a USB stick (the card is looked for by the same polling that watches the USB ports).
  UniquePointer<hardware::RtsxDriver> card_reader;
  UniquePointer<hardware::SdSlotSource> sd_slot;
  if (paging_ok) {
    for (uint32_t i = 0; i < pci.device_count() && !card_reader; ++i) {
      hardware::PciDeviceInfo d;
      if (!pci.pci_device(i, &d) || !hardware::RtsxDriver::supports(d)) continue;
      card_reader = UniquePointer<hardware::RtsxDriver>::make(shared_allocator, shared_allocator);
      if (!card_reader) break;
      const hardware::RtsxDriver::Outcome outcome = card_reader->start(pci, d, register_mapper);
      Entry(outcome == hardware::RtsxDriver::Outcome::Started ? Level::Ok : Level::Warning, "Storage").text("SD card reader: ").text(hardware::RtsxDriver::outcome_name(outcome));
      if (outcome == hardware::RtsxDriver::Outcome::Started) {
        sd_slot = UniquePointer<hardware::SdSlotSource>::make(shared_allocator, *card_reader->host(), shared_allocator);
        if (sd_slot) storage.add_source(sd_slot.get());
      } else {
        card_reader = UniquePointer<hardware::RtsxDriver>();
      }
    }
  }
#endif
#ifdef TCOS_SELFTESTS
  if (!run_storage_demo(storage, shared_allocator)) console::puts("  storage self-check incomplete\n");
  if (!run_filesystem_demo(storage, shared_allocator)) console::puts("  filesystem self-check incomplete\n");

  console::puts("Thread safety (concurrent use of the shared subsystems):\n");
  if (!run_thread_safety_demo(storage, stacks, shared_allocator)) console::puts("  thread-safety self-check incomplete\n");
#endif

  // Image signal processor: a hardware one if the machine has a known ISP,
  // otherwise the software pipeline.
  hardware::SystemImageSignalProcessor system_isp(pci);
  hardware::IImageSignalProcessor& isp = system_isp.isp();
  Entry(Level::Ok, "ISP").text(isp.name());
#ifdef TCOS_SELFTESTS
  const bool isp_drawn = gpu && run_isp_demo(*gpu, isp, shared_allocator);
  if (gpu) {
    // These demos take over the whole screen: what is said meanwhile goes to the debug console only, and the console is attached afresh afterwards.
    console::set_screen_output(false);
    const bool graphics_ok = run_graphics_demo(system_graphics, shared_allocator);
    const bool gui_ok = run_gui_demo(system_graphics, shared_allocator);
    console::set_screen_output(true);
    console::use_gpu(gpu);
    Entry(isp_drawn ? Level::Ok : Level::Fault, "Self-test").text("ISP demo ").text(isp_drawn ? "drawn" : "failed");
    Entry(graphics_ok ? Level::Ok : Level::Fault, "Self-test").text("graphics demo ").text(graphics_ok ? "ok" : "FAILED");
    Entry(gui_ok ? Level::Ok : Level::Fault, "Self-test").text("GUI demo ").text(gui_ok ? "ok" : "FAILED");
  }
#endif

  // Hypervisor guest services. QEMU: the host's entropy pool (virtio-rng), the memory balloon (virtio-balloon), the crash notification (pvpanic).
  // VirtualBox: its guest device (pointer integration, display size requests, balloon, heartbeat). Before the input devices, which use its pointer.
  hardware::SystemGuestServices guest(pci, shared_allocator, st);
  guest.initialize();
  if (guest.entropy()) Entry(Level::Ok, "Guest").text("virtio-rng: host entropy available");
  desktop::set_system_entropy(guest.entropy());      // (what programs' random bytes come from on a CPU without RDRAND)
  if (guest.balloon()) Entry(Level::Ok, "Guest").text("virtio-balloon: ").dec(guest.balloon()->target_pages() / 256).text(" MiB requested by the host");
  if (guest.virtualbox()) Entry(Level::Ok, "Guest").text("VirtualBox guest device: pointer integration, display requests, balloon, heartbeat");
  if (hardware::PvPanic::present()) Entry(Level::Ok, "Guest").text("pvpanic: crashes are reported to the host");
  if (guest.balloon() || guest.virtualbox()) {
    // (The service thread follows the host: balloon targets, and VirtualBox's pointer, window size and heartbeat.)
    if (!guest.start_service()) Entry(Level::Warning, "Guest").text("could not start the guest service; the host's requests are ignored");
  }

  // Hyper-V: the processor interface, VMBus and the integration components (heartbeat, shutdown, time). Needs the kernel's interrupt tables.
  hardware::SystemHyperV hyperv(shared_allocator);
  bool hyperv_restart = false;
  if (hyperv.initialize()) {
    Entry(Level::Ok, "Hyper-V").text("hypervisor interface, virtual processor ").dec(hyperv.platform()->vp_index());
    if (!hyperv.vmbus_connected()) {
      Entry(Level::Info, "Hyper-V").text("no VMBus connection; the integration services are not running");
    } else {
      Entry(Level::Ok, "Hyper-V").text("VMBus connected, ").dec(hyperv.vmbus()->offer_count()).text(" devices offered");
      hardware::HyperVIntegration* ic = hyperv.integration();
      Entry(ic->heartbeat_running() && ic->shutdown_running() ? Level::Ok : Level::Warning, "Hyper-V")
          .text("integration services: heartbeat ").text(ic->heartbeat_running() ? "yes" : "no")
          .text(", shutdown ").text(ic->shutdown_running() ? "yes" : "no")
          .text(", time ").text(ic->timesync_running() ? "yes" : "no");
      if (!hyperv.start_service(static_cast<int32_t>(cpu.current_core()))) Entry(Level::Warning, "Hyper-V").text("could not start the VMBus service thread");
    }
  }

  // VMware: the host's power and window-size commands over the backdoor message channel (the pointer is taken up with the input devices).
  hardware::VmwareTools vmware_tools;
  bool vmware_restart = false;
  bool program_restart = false;      // a Windows program called NtShutdownSystem(restart)
  bool desktop_restart = false;      // the desktop asked for a restart (Restart Now after an installation)
  if (hardware::Backdoor::probe()) {
    Entry(Level::Ok, "VMware").text("backdoor, version ").dec(hardware::Backdoor::version()).text(", product ").dec(hardware::Backdoor::product());
    if (vmware_tools.start()) Entry(Level::Ok, "VMware").text("tools channel: power commands and window size");
    else Entry(Level::Info, "VMware").text("the host has no tools message channel; power commands and window size are not followed");
  }

  // Game controllers: Xbox 360 and Xbox One/Series pads, DualShock 4, DualSense, Switch Pro, Valve's Steam Controllers and the Steam Deck's
  // controller, and HID joysticks on USB, in player slots (those plugged in later too). Windows programs read them through XInput (xinput1_4.dll over NtTcosGamepad); the keyboard and mouse drivers below
  // leave them alone.
  hardware::GameControllerService game_controllers(&usb, shared_allocator);
  game_controllers.set_notifier([](void*, StringView text) {
    console::debug_puts("Game controller: ");
    console::debug_puts(text);
    console::debug_puts("\n");
  }, nullptr);
  hardware::install_windows_gamepad(&game_controllers);
  hardware::install_linux_gamepads(&game_controllers);      // /dev/input/eventN and jsN for Linux programs (src/Process/LinuxInput.hpp)

  // Input devices: PS/2, USB HID and virtio-input, merged into one keyboard and mouse.
  hardware::SystemInput input(pci, usb, shared_allocator, st);
  // SteamVR's Lighthouse devices (headset sensors, Watchman dongles: docs/ValveHardware.md), polled for their IMU, pulses and controller inputs.
  hardware::VrDeviceService vr_devices(&usb, shared_allocator);
  vr_devices.set_notifier([](void*, StringView text) {
    console::debug_puts("VR: ");
    console::debug_puts(text);
    console::debug_puts("\n");
  }, nullptr);
  input.set_usb_filter([](void*, hardware::IUsbHostController& host, uint32_t port) {
    return hardware::GameControllerService::is_game_controller(host, port) || hardware::VrDeviceService::is_vr_device(host, port);
  }, nullptr);
  input.set_usb_interface_filter([](void*, hardware::IUsbHostController& host, uint32_t port, uint8_t interface_number) {
    // (a FIDO authenticator's interface belongs to the security key service; its keyboard interface, if it has one, stays an input device)
    hardware::UsbSecurityKeyChannel fido;
    return hardware::GameControllerService::claims_interface(host, port, interface_number) ||
           (hardware::find_usb_security_key(host, port, &fido) && fido.interface_number == interface_number);
  }, nullptr);
  // USB security keys (FIDO2 / U2F): what signs for the "sk-" SSH keys. Touched when a login asks.
  static hardware::UsbSecurityKeys security_keys(shared_allocator, usb, [](uint32_t milliseconds) { kernel::sleep_ms(milliseconds); });
  network::set_security_key_device(&security_keys);
  // Smart cards: the USB CCID readers (those plugged in later too) under the PC/SC resource manager, which the Remote Desktop
  // redirection offers to remote computers (docs/SmartCards.md).
  static smartcard::SmartCardManager smart_cards(shared_allocator);
  static smartcard::SmartCardService smart_card_service(shared_allocator, &usb, smart_cards);
  if (const uint32_t readers = smart_card_service.initialize()) Entry(Level::Ok, "Smart card").dec(readers).text(" CCID reader(s)");
  smartcard::set_system_smart_cards(&smart_cards);
  if (!smart_card_service.start_service()) Entry(Level::Warning, "Smart card").text("could not start the smart-card service; cards and readers are not seen");
#ifdef TCOS_BLUETOOTH
  hardware::HidOverGatt bluetooth_hid(shared_allocator);      // Bluetooth keyboards and mice: a profile for the Bluetooth manager and a source of input devices for SystemInput (it outlives both)
  bluetooth_hid.set_game_controllers(&game_controllers);      // (LE game controllers go to the player slots instead)
  hardware::HidpHost bluetooth_classic_hid(shared_allocator);  // classic HID (HIDP): DualShock 4, DualSense, Switch Pro and other classic pads, keyboards and mice
  bluetooth_classic_hid.set_game_controllers(&game_controllers);
#endif
  input.set_vmmdev(guest.virtualbox());
  input.initialize();
  if (!game_controllers.start()) Entry(Level::Warning, "Gamepad").text("could not start the game controller service; pads plugged in later are not seen");
  for (uint32_t player = 0; player < hardware::GameControllerService::kMaxPlayers; ++player) {
    hardware::gamepad::Info info;
    if (game_controllers.info(player, &info))
      Entry(Level::Ok, "Gamepad").text(info.name).text(" (").text(hardware::gamepad::protocol_name(info.protocol)).text("): player ").dec(player + 1);
  }
  if (!vr_devices.start()) Entry(Level::Warning, "VR").text("could not start the VR device service; devices plugged in later are not seen");
  for (uint32_t i = 0; i < vr_devices.count(); ++i) {
    hardware::VrDeviceInfo info;
    if (vr_devices.info(i, &info)) Entry(Level::Ok, "VR").text(info.name).text(info.connected ? "" : " (waiting for its device)");
  }
  // The touchpad and the touchscreen of a laptop are HID devices on an I2C bus behind the chipset (ACPI PNP0C50): found through the ACPI tables, and added to the mouse.
  hardware::AcpiTables i2c_acpi_tables(st);
  hardware::SystemAcpiHost i2c_acpi_host(&pci, paging_ok ? &mmio : nullptr);
  hardware::MmioI2cRegisterSource i2c_registers(register_mapper);
  hardware::PlatformI2cHid i2c_hid(shared_allocator, pci, i2c_registers, register_mapper, clock, i2c_acpi_host);
  // Pens and sensors: any driver adds its devices here; the pen is also an absolute mouse, so every program works with it.
  hardware::CompositePen pens;
  hardware::PenMouse pen_mouse(pens);
  hardware::SensorHub sensors;
  input.mice().add(&pen_mouse);
  i2c_hid.set_pens(&pens);
  i2c_hid.set_touches(&input.touches());
  i2c_hid.set_sensors(&sensors);
  if (paging_ok && i2c_acpi_tables.initialize()) {
    const uint32_t started = i2c_hid.start(i2c_acpi_tables, input.mice());
    for (uint32_t i = 0; i < i2c_hid.report_count(); ++i) {
      const hardware::PlatformI2cHid::Report& r = i2c_hid.report(i);
      Entry(r.outcome == hardware::PlatformI2cHid::Outcome::Started ? Level::Ok : Level::Warning, "Input").text("I2C HID ").text(r.device).text(": ").text(hardware::PlatformI2cHid::outcome_name(r.outcome)).text(r.pen ? ", with a pen" : "");
      if (r.sensors) Entry(Level::Ok, "Sensor").text("I2C HID ").text(r.device).text(": ").dec(r.sensors).text(" sensor(s)");
    }
    if (started) Entry(Level::Info, "Input").dec(started).text(" pointing device(s) on I2C");
  }
#ifdef TCOS_ISH
  // The Intel sensor hub: its sensors (accelerometer, gyroscope, magnetometer, ambient light) join the I2C and ACPI ones in the sensor hub.
  UniquePointer<hardware::IshDriver> ish;
  if (paging_ok) {
    for (uint32_t i = 0; i < pci.device_count() && !ish; ++i) {
      hardware::PciDeviceInfo d;
      if (!pci.pci_device(i, &d) || !hardware::IshDriver::supports(d)) continue;
      ish = UniquePointer<hardware::IshDriver>::make(shared_allocator, shared_allocator);
      if (!ish) break;
      const hardware::IshDriver::Outcome outcome = ish->start(pci, d, register_mapper, &sensors);
      Entry(outcome == hardware::IshDriver::Outcome::Started ? Level::Ok : Level::Warning, "Sensor").text("Intel sensor hub: ").text(hardware::IshDriver::outcome_name(outcome));
      if (outcome == hardware::IshDriver::Outcome::Started) Entry(Level::Info, "Sensor").dec(ish->sensor_count()).text(" sensor(s) through the ISH");
      else ish = UniquePointer<hardware::IshDriver>();
    }
  }
#endif
#ifdef TCOS_AMD_SFH
  // The AMD Sensor Fusion Hub (Ryzen laptops: the Framework Laptop's ambient light sensor, the motion sensors of convertibles): its sensors join the others.
  UniquePointer<hardware::AmdSfhDriver> sfh;
  if (paging_ok) {
    for (uint32_t i = 0; i < pci.device_count() && !sfh; ++i) {
      hardware::PciDeviceInfo d;
      if (!pci.pci_device(i, &d) || !hardware::AmdSfhDriver::supports(d)) continue;
      sfh = UniquePointer<hardware::AmdSfhDriver>::make(shared_allocator, shared_allocator);
      if (!sfh) break;
      const hardware::AmdSfhDriver::Outcome outcome = sfh->start(pci, d, register_mapper, &sensors);
      Entry(outcome == hardware::AmdSfhDriver::Outcome::Started ? Level::Ok : Level::Warning, "Sensor").text("AMD sensor fusion hub (").text(hardware::AmdSfhDriver::generation_name(sfh->generation())).text("): ").text(hardware::AmdSfhDriver::outcome_name(outcome));
      if (outcome == hardware::AmdSfhDriver::Outcome::Started) Entry(Level::Info, "Sensor").dec(sfh->sensor_count()).text(" sensor(s) through the SFH");
      else sfh = UniquePointer<hardware::AmdSfhDriver>();
    }
  }
#endif
  Entry(input.keyboards().count() ? Level::Ok : Level::Warning, "Input").dec(input.keyboards().count()).text(" keyboards");
  for (uint32_t i = 0; i < input.keyboards().count(); ++i) Entry(Level::Info, "Input").text("  ").text(input.keyboards().at(i)->name());
  Entry(input.mice().count() ? Level::Ok : Level::Warning, "Input").dec(input.mice().count()).text(" mice");
  for (uint32_t i = 0; i < input.mice().count(); ++i) Entry(Level::Info, "Input").text("  ").text(input.mice().at(i)->name());

  // Printers: those on USB are found on the bus (network printers are added by address, by whoever knows it).
  hardware::SystemPrinters printers(shared_allocator);
  printers.discover_usb(usb);
  Entry(Level::Ok, "Printer").dec(printers.count()).text(" USB printers");
  for (uint32_t i = 0; i < printers.count(); ++i) Entry(Level::Info, "Printer").text("  ").text(printers.at(i)->name());
  // USB printers come and go: the service watches for that and delivers the USB printers' jobs.
  if (!printers.start_service([](void*, StringView text) {
        console::debug_puts("Printer: ");
        console::debug_puts(text);
        console::debug_puts("\n");
      }, nullptr))
    Entry(Level::Warning, "Printer").text("could not start the printer service; USB printers plugged in later are not seen and jobs are not delivered");

  // The devices no driver here took from the firmware: they still reach all memory.
  if (dma_protection.on()) {
    hardware::PciDeviceInfo function;
    for (uint32_t i = 0; pci.pci_device(i, &function); ++i) {
      if (function.class_code == 0x06 || (function.class_code == 0x08 && function.subclass == 0x06)) continue;   // (bridges, the IOMMU itself)
      if (dma_protection.access(function.address) != hardware::DmaAccess::Everything) continue;
      Entry(Level::Info, "IOMMU").text("PCI ").hex(function.address.bus).text(":").hex(function.address.device).text(".").dec(function.address.function)
          .text(" (").hex(function.vendor_id).text(":").hex(function.device_id).text(", class ").hex(function.class_code).text(" ").hex(function.subclass)
          .text(") reaches all memory: no driver took it over from the firmware");
    }
  }
  report_iommu_faults();
  // The log is read before the desktop covers it: a clean boot pauses a moment, a boot with warnings
  // or failures waits (up to 15 s) for a key so they can be read.
  const uint32_t warnings = bootlog::warnings(), faults = bootlog::faults();
  {
    console::Guard guard;
    console::puts("\n");
    if (faults || warnings) {
      Entry(faults ? Level::Fault : Level::Warning, "Boot").dec(faults).text(" failures, ").dec(warnings).text(" warnings: press a key to continue");
    } else {
      Entry(Level::Ok, "Boot").text("hardware ready, starting the desktop");
    }
  }
  wait_for_key(st, input, faults || warnings ? 15000000 : 1500000);

#ifdef TCOS_WINE_TEST_PROGRAM
  // Deliberately here, not with TCOS_USERMODE_DEMO above: every detach_firmware_drivers() caller (Network, Storage) has already run, so whatever a PE
  // program's execution leaves behind cannot crash one of those calls the way it does when a PE program runs before them (see UserModeDemo.hpp).
  const bool wine_test_ran = run_wine_test_program(shared_allocator);
  // (scripts/winetest.sh judges the tests from the log; the machine has nothing more to do once they ended)
  if (hardware::QemuTestExit::probe()) {
    console::puts("test-exit: wine test program ended\n");
    (void)hardware::QemuTestExit::exit(wine_test_ran ? hardware::QemuTestExit::kPassed : hardware::QemuTestExit::kFailed);
  }
  if (hardware_test.active()) {   // (the machine shuts down as soon as the desktop is up)
    console::puts(wine_test_ran ? "test-exit: passed, shutting down\n" : "test-exit: failed, shutting down\n");
    hardware_test.request_end();
  }
#endif

  // MIDI (set up before the desktop, which is gone first: songs on the hardware are silenced when the player closes): an MPU-401 port if the machine has one, and the USB MIDI devices (keyboards, controllers, synthesizers). A song is played on the hardware
  // that makes sound when there is some, else synthesized by the media player; what a keyboard plays goes to the same hardware or, with none, to
  // a software synthesizer through the mixer.
  hardware::X86MidiPortIo midi_ports;
  hardware::Mpu401Output midi_usual(midi_ports, hardware::Mpu401Output::kUsualBase);   // (0x300, the other base, is a network card's)
  hardware::UsbMidiService usb_midi(&usb, mixer.get(), shared_allocator);
  if (midi_usual.initialize()) {
    usb_midi.set_fallback_output(&midi_usual);
    Entry(Level::Ok, "MIDI").text("MPU-401 output at port 0x330");
  }
  if (!usb_midi.start()) Entry(Level::Warning, "MIDI").text("could not start the USB MIDI service; keyboards plugged in later are not seen");
  for (uint32_t i = 0; i < usb_midi.device_count(); ++i) {
    hardware::UsbMidiService::DeviceInfo info;
    if (usb_midi.device_info(i, &info))
      Entry(Level::Ok, "MIDI").text(info.name).text(info.input ? (info.output ? ": keys and output" : ": keys") : ": output").text(info.synthesizer ? ", a synthesizer" : "");
  }

  // What the computer manager's Hardware tab lists: every subsystem above, looked at again once a second (hot-plugged devices come and go).
  SystemInventory inventory(shared_allocator);
  inventory.set_cpu(&cpu);
  inventory.set_memory(ram.total_bytes(), ram.usable_bytes());
  inventory.set_gpu(gpu);
  inventory.set_monitors(&monitors);
  inventory.set_storage(&storage);
  inventory.set_network(&network);
  inventory.set_audio(&audio);
  inventory.set_midi(&usb_midi, &midi_usual);
  inventory.set_input(&input);
  inventory.set_usb(&usb);
  inventory.set_printers(&printers);
  inventory.set_cameras(&cameras);
  inventory.set_pci(&pci);
  SystemNetworkDetails network_details(network, stacks);
  SystemWirelessDetails wireless_details(network);

  // The desktop: runs until Shut Down is chosen from the Start menu (or, with no display, until a key).
  // The monitors become the display: the surface is as big as all of them side by side, and when a monitor shows its picture at another size
  // (a resolution that is not what the desktop was drawn for, or a scale) the pictures go through MonitorDisplay. Applying again, after a change
  // in Display Settings or a hot plug, builds the renderer for the new size.
  // HiDPI: with a monitor at a scale (125 % .. 400 %) the desktop draws at it (SystemMonitors::render_percent): the renderer is
  // the device's one at that size under a ScaledRenderer2D, which the desktop keeps (its coordinates stay the layout's); programs that draw at the scale are
  // drawn 1:1 through it (IRenderer2D::device()).
  // Monitors at different scales are each drawn at their own (MonitorRenderers: a view per monitor, the desktop's calls going to all of them).
  // Monitors on another GPU: the desktop's damage is copied to that GPU's screen under the lock GraphicsPool::present_image() takes there.
  struct PoolScreenGuard final : hardware::IScreenGuard {
    kernel::Mutex* lock = nullptr;
    void acquire() override { if (lock) lock->lock(); }
    void release() override { if (lock) lock->unlock(); }
  };
  struct DisplayPipeline {
    hardware::SystemMonitors* monitors;
    graphics::SystemGraphics* graphics;
    hardware::MonitorDisplay* display;
    graphics::ScaledRenderer2D* scaled;
    hardware::MonitorRenderers* views;
    graphics::ICellTextFace* text;
    bool per_monitor = false;
    graphics::GraphicsPool* pool = nullptr;
    PoolScreenGuard guards[hardware::GpuTopology::kMaxAdapters];
    static graphics::IRenderer2D* apply(void* context) {
      auto* self = static_cast<DisplayPipeline*>(context);
      if (!self->monitors->apply()) return nullptr;
      hardware::ScanoutPlacement placements[16];
      const uint32_t count = self->monitors->physical_placements(placements, 16);
      const uint32_t k = self->monitors->render_percent();
      hardware::MonitorTarget targets[hardware::MonitorLayout::kMaxMonitors];
      const uint32_t target_count = self->monitors->targets(targets, hardware::MonitorLayout::kMaxMonitors);
      for (uint32_t i = 0; i < target_count; ++i)
        if (self->pool && targets[i].gpu_index < hardware::GpuTopology::kMaxAdapters) {
          self->guards[targets[i].gpu_index].lock = self->pool->present_lock(targets[i].gpu_index);
          targets[i].guard = &self->guards[targets[i].gpu_index];
        }
      self->per_monitor = false;
      if (self->views && self->scaled && target_count == 0 && hardware::MonitorRenderers::mixed_scales(self->monitors->layout()) &&
          self->views->update(self->monitors->layout(), placements, count, self->text,
                              self->graphics->render_node().accelerated() ? self->graphics->render_node().gpu_device() : nullptr)) {      // (on the GPU when there is one)
        self->graphics->set_display_override(nullptr);
        self->graphics->reset_renderer();      // (the device is drawn by the views now)
        self->scaled->set_device(self->views->renderer(), 100);
        self->per_monitor = true;
        return self->scaled;
      }
      const bool compose = self->monitors->needs_compositing() &&
                           self->display->update(self->monitors->layout(), placements, count, k, ArrayView<const hardware::MonitorTarget>(targets, target_count));
      self->graphics->set_display_override(compose ? self->display : nullptr);
      self->graphics->reset_renderer();
      graphics::IRenderer2D* device = self->graphics->renderer_2d();
      if (!device || !self->scaled) return device;
      self->scaled->set_device(*device, compose ? k : 100);
      return self->scaled;
    }
  };
  UniquePointer<hardware::MonitorDisplay> monitor_display = gpu ? UniquePointer<hardware::MonitorDisplay>::make(shared_allocator, *gpu, shared_allocator) : UniquePointer<hardware::MonitorDisplay>();
  UniquePointer<graphics::ScaledRenderer2D> scaled_renderer;
  UniquePointer<graphics::CellTextFace> cell_text;      // (the desktop's text at the device's resolution when it is scaled)
  if (graphics::IRenderer2D* first = gpu ? system_graphics.renderer_2d() : nullptr) {
    scaled_renderer = UniquePointer<graphics::ScaledRenderer2D>::make(shared_allocator, shared_allocator, *first, 100);
    cell_text = UniquePointer<graphics::CellTextFace>::make(shared_allocator, shared_allocator);
    if (scaled_renderer && cell_text && cell_text->ready()) scaled_renderer->set_text_face(cell_text.get());
  }
  UniquePointer<hardware::MonitorRenderers> monitor_views = gpu ? UniquePointer<hardware::MonitorRenderers>::make(shared_allocator, *gpu, shared_allocator) : UniquePointer<hardware::MonitorRenderers>();
  DisplayPipeline display_pipeline{&monitors, &system_graphics, monitor_display.get(), scaled_renderer.get(), monitor_views.get(),
                                   cell_text && cell_text->ready() ? cell_text.get() : nullptr};
  display_pipeline.pool = &graphics_pool;
#ifdef TCOS_DISPLAY_ROTATION
  // A build that turns the primary monitor (testing rotation in QEMU: -DTCOS_DISPLAY_ROTATION=90).
  if (const hardware::MonitorSlot* primary = monitors.layout().primary()) {
    hardware::MonitorRotation forced;
    if (hardware::rotation_from_degrees(TCOS_DISPLAY_ROTATION, &forced) && monitors.set_rotation(primary->id, forced))
      Entry(Level::Info, "Monitors").text("primary monitor turned ").dec(hardware::rotation_degrees(forced)).text(" degrees (TCOS_DISPLAY_ROTATION)");
  }
#endif
  if (gpu && monitor_display && (monitors.layout().count() > 1 || monitors.needs_compositing())) {
    if (DisplayPipeline::apply(&display_pipeline)) {
      Entry(Level::Ok, "Monitors").dec(monitors.layout().enabled_count()).text(" monitors, desktop ").dec(monitors.desktop_width()).text("x").dec(monitors.desktop_height())
          .text(monitor_display->target_count() ? ", spanning " : "").text(monitor_display->target_count() ? "several GPUs" : "");
    } else {
      Entry(Level::Warning, "Monitors").text("the display device cannot show the monitors separately; using one");
    }
  }
  graphics::IRenderer2D* renderer = gpu ? (display_pipeline.per_monitor ? &monitor_views->renderer() : system_graphics.renderer_2d()) : nullptr;
  if (renderer && scaled_renderer && display_pipeline.per_monitor) {
    scaled_renderer->set_device(*renderer, 100);      // (every monitor at its own scale: the views)
    renderer = scaled_renderer.get();
  } else if (renderer && scaled_renderer) {      // (the desktop draws through the scaling renderer, so that a later change of scale keeps it)
    scaled_renderer->set_device(*renderer, monitor_display && monitor_display->width() != 0 && renderer->extent().width == monitor_display->width()
                                               ? monitor_display->render_percent() : 100);
    renderer = scaled_renderer.get();
  }
  if (renderer) {
    // The desktop runs on a thread with a full-size stack: the page layout in the browser's tick is deeper than the boot stack.
    kernel::run_on_large_stack([&] {
    // The merged keyboard and mouse are always handed over, even when there are none yet: USB ones may be plugged in later.
    kernel::Clipboard clipboard(shared_allocator);  // copy and paste between the desktop's programs; outlives the desktop
    desktop::Desktop desktop(shared_allocator, *renderer, &input.keyboard(), &input.mouse());
    desktop.set_touch(&input.touches());      // (touchscreens: virtio-multitouch and the I2C ones)
    desktop.set_pens(&pens, &pen_mouse);       // (the pen mouse stops: the desktop moves the pointer with pens nobody takes)
    // Tablets, touchscreens and pens span the pixels as the display device shows them: through the monitors (turned, scaled) to the desktop.
    desktop.set_absolute_map([](void* context, uint32_t x, uint32_t max_x, uint32_t y, uint32_t max_y, int32_t* out_x, int32_t* out_y) {
      return static_cast<const hardware::SystemMonitors*>(context)->absolute_to_desktop(x, max_x, y, max_y, out_x, out_y);
    }, &monitors);
    desktop.window().show_cursor(input.mice().count() > 0);
    InputHotplugContext input_hotplug{&input, &desktop};
    input.set_notifier(on_input_change, &input_hotplug);
    if (!input.start_service()) Entry(Level::Warning, "Input").text("could not start hot-plug polling; USB keyboards and mice plugged in later are not seen");
    // Network shares (SMB, NFS, SFTP, FTPS): folders of the explorer's tree whose contents are the shares of the servers the user goes to.
    TimingEntropy timing_entropy;
    crypto::CpuEntropySource cpu_entropy;
    crypto::IEntropySource* tpm_entropy_source = nullptr;      // the TPM's generator, where the system has a TPM and was built to use it
    uint8_t tpm_seed[32] = {};
    bool have_tpm_seed = false;
#ifdef TCOS_TPM
    hardware::TpmDriver tpm(shared_allocator);
    UniquePointer<hardware::TpmEntropySource> tpm_entropy;
    if (paging_ok) {
      hardware::AcpiTables tpm_tables(st);
      const ConstByteView table = tpm_tables.initialize() ? tpm_tables.find("TPM2") : ConstByteView();
      const hardware::TpmDriver::Outcome outcome = tpm.start(table, register_mapper);
      Entry(outcome == hardware::TpmDriver::Outcome::Started ? Level::Ok : Level::Info, "TPM").text(outcome == hardware::TpmDriver::Outcome::Started ? tpm.device()->transport_name() : "").text(outcome == hardware::TpmDriver::Outcome::Started ? ": started" : hardware::TpmDriver::outcome_name(outcome));
      if (outcome == hardware::TpmDriver::Outcome::Started) {
        uint32_t manufacturer = 0, firmware = 0;
        if (tpm.device()->property(hardware::tpm::kPtManufacturer, &manufacturer) && tpm.device()->property(hardware::tpm::kPtFirmwareVersion1, &firmware)) {
          char vendor[5] = {static_cast<char>(manufacturer >> 24), static_cast<char>(manufacturer >> 16), static_cast<char>(manufacturer >> 8), static_cast<char>(manufacturer), 0};
          for (char& c : vendor) if (c && (c < 0x20 || c > 0x7E)) c = '?';
          Entry(Level::Info, "TPM").text("manufacturer ").text(vendor).text(", firmware ").dec(firmware >> 16).text(".").dec(firmware & 0xFFFF);
        }
        have_tpm_seed = tpm.device()->get_random(ByteView(tpm_seed, sizeof tpm_seed));
        tpm_entropy = UniquePointer<hardware::TpmEntropySource>::make(shared_allocator, *tpm.device());
        if (tpm_entropy) tpm_entropy_source = tpm_entropy.get();
      }
    }
#endif
    crypto::IEntropySource& smb_entropy = crypto::CpuEntropySource::available() ? static_cast<crypto::IEntropySource&>(cpu_entropy)
        : guest.entropy() ? *guest.entropy() : tpm_entropy_source ? *tpm_entropy_source : static_cast<crypto::IEntropySource&>(timing_entropy);
    crypto::DrbgRandom smb_random(smb_entropy);
    crypto::DrbgRandom web_random(smb_entropy);   // crypto.getRandomValues() and the keys web pages make
    if (web_random.initialize(ConstByteView(tpm_seed, have_tpm_seed ? sizeof tpm_seed : 0))) browser::set_system_random(&web_random);   // (the TPM's bytes are added to the seed)
    network::StackSetNetwork smb_network(stacks);
    // Databases for the programs that want them, reached over the same interfaces. Encrypted connections and SQLite files need the root certificates and
    // the volumes, which are given once those are there (below).
    database::SystemDatabases databases(shared_allocator, smb_network, &smb_random);
    databases.set_clock(smb_filetime, st);
    desktop.set_databases(&databases.manager());
    // Web pages for the browser, over the same interfaces. https:// is given its trust store once the volumes are mounted (below).
    browser::HttpPageLoader page_loader(stacks, shared_allocator);
    desktop.set_page_loader(&page_loader);
    Entry(Level::Info, "Database").dec(databases.manager().driver_count()).text(" drivers: PostgreSQL, MySQL, SQL Server, Oracle, Db2, SQLite, MongoDB, Redis");
    network::SmbEnvironment smb_environment;
    smb_environment.random = &smb_random;
    smb_environment.filetime = smb_filetime;
    smb_environment.context = st;
    network::SmbFileSystem smb(smb_network, shared_allocator, smb_environment);
    SmbLoginContext smb_login{&smb};
    network::NfsFileSystem nfs(smb_network, shared_allocator);
    NfsLoginContext nfs_login{&nfs};
    network::HostTrust host_trust(shared_allocator);   // the host keys and certificates seen first
    // The keys that SSH logins and Linux programs (through $SSH_AUTH_SOCK) sign with, until they are removed. Before the file system that uses it.
    network::SshAgent ssh_agent(shared_allocator, smb_random, &ssh_agent_clock_ms, nullptr);
    network::SftpFileSystem sftp(smb_network, shared_allocator, smb_random, host_trust);
    sftp.set_agent(&ssh_agent);
    PasswordLoginContext<network::SftpFileSystem> sftp_login{&sftp};
    network::FtpEnvironment ftp_environment;
    ftp_environment.random = &smb_random;
    ftp_environment.trust = &host_trust;
    // Asks the router (PCP, NAT-PMP, UPnP) to let an FTP server's data connection in, for active mode from behind NAT. Before the file system.
    network::PortMapper port_mapper(shared_allocator, smb_random);
    network::FtpFileSystem ftps(smb_network, shared_allocator, ftp_environment);
    ftps.set_port_mapper(&port_mapper);
    PasswordLoginContext<network::FtpFileSystem> ftps_login{&ftps};
    TransferAccess transfer_access(shared_allocator, sftp, ftps, host_trust, ssh_agent);
    desktop.set_transfer_access(&transfer_access);
    desktop.set_transfer_random(&smb_random);
    sync_wall_clock(st);
    filesystem::set_unix_clock(wall_clock_seconds, nullptr);   // before the volumes are mounted: they stamp what they create
    SystemFileSystem explorer_files(shared_allocator, storage, hardware_test.boot_disk_only());
    struct HardwareTestFile {   // (the log's copy on the boot volume ends before the volumes do)
      hardware_test::Service& test;
      ~HardwareTestFile() { test.stop_file(); }
    } hardware_test_file{hardware_test};
    if (!hardware_test.start_file(explorer_files.file_system())) Entry(Level::Warning, "Hardware test").text("the log's copy on the boot volume could not be started");
    if (proofing::ProofingService* proofing_service = proofing::service()) {
      // (no file yet means no words taught yet; a file that cannot be read leaves the dictionary empty)
      if (proofing_service->load_user_dictionary(explorer_files.file_system()) == proofing::Status::Ok) {
        String line(shared_allocator);
        if (line.assign("Proofing: ") && line.append_uint(proofing_service->user_dictionary().count()) && line.append(" user words\n")) console::debug_puts(line.view());
      }
    }
    // The Xbox Wireless Adapter's firmware (Microsoft's, which the user copies to /firmware: docs/GameControllers.md) can be read from now on;
    // an adapter the game controller service took up before this starts at its next poll.
    hardware::FileSystemFirmwareSource xbox_adapter_firmware(explorer_files.file_system(), shared_allocator);
    hardware::XboxWirelessEnvironment xbox_adapter_environment;
    xbox_adapter_environment.firmware = &xbox_adapter_firmware;
    xbox_adapter_environment.log = [](void*, StringView text) {
      console::debug_puts("Game controller: ");
      console::debug_puts(text);
      console::debug_puts("\n");
    };
    hardware::set_xbox_wireless_environment(&xbox_adapter_environment);
    struct XboxAdapterEnvironmentGuard {
      ~XboxAdapterEnvironmentGuard() { hardware::set_xbox_wireless_environment(nullptr); }   // (before the file system goes)
    } xbox_adapter_environment_guard;
    desktop::KernelProgramLauncher program_launcher(shared_allocator);      // what the terminals run programs with
#ifdef TCOS_AMD_NPU
    // The AMD NPU: its firmware (/Linux/lib/firmware/amdnpu, else the one on the boot volume) is validated and started, and on an XDNA 2 the tile programs are compiled and tried; the assistant then
    // multiplies on it. Polled, without an interrupt. None of it has run on a real NPU yet: the test decides (-DTCOS_AMD_NPU=OFF leaves it out).
    if (clock_ok && paging_ok && system_npu.amd_present()) {
      ByteBuffer amd_npu_firmware(shared_allocator), amd_npu_certificate(shared_allocator);   // (the device keeps copies)
      FixedString<48> amd_npu_firmware_name;
      if (!hardware::amd_xdna_read_firmware(explorer_files.file_system(), shared_allocator, system_npu.amd_identity(), amd_npu_firmware, amd_npu_certificate, &amd_npu_firmware_name)) {
        Entry(Level::Info, "NPU").text("no firmware for it in /Linux/lib/firmware/amdnpu or /EFI/firmware/amdnpu; the NPU stays off");
      } else {
        const hardware::AmdXdnaError amd_npu_error =
            system_npu.start_amd_device(pci, &register_mapper, shared_allocator, amd_npu_firmware.view(), amd_npu_certificate.view(), &clock);
        Entry(amd_npu_error == hardware::AmdXdnaError::None && system_npu.npu().computes_in_hardware() ? Level::Ok : Level::Warning, "NPU")
            .text("firmware ").text(amd_npu_firmware_name.c_str()).text(": ").text(system_npu.description());
        // On a test machine (scripts/hil-run.py): how fast it multiplies, against the CPU, at the size of a large language model's layer.
        if (hardware_test.active() && system_npu.npu().computes_in_hardware()) {
          const NpuBenchmark bench = run_npu_benchmark(system_npu.npu(), system_npu.cpu_npu(), shared_allocator, clock, 4096, 4096, 64);
          Entry(bench.ran && bench.correct ? Level::Info : Level::Warning, "NPU")
              .text("4096x4096 by 64 vectors: NPU ").dec(bench.npu_us).text(" us (").dec(bench.npu_mops()).text(" MOPS), CPU ").dec(bench.cpu_us)
              .text(" us (").dec(bench.cpu_mops()).text(" MOPS)").text(bench.ran ? (bench.correct ? ", same sums" : ", SUMS DIFFER") : ", did not run");
        }
      }
    }
#endif
#ifdef TCOS_INTEL_NPU
    // The Intel NPU: the firmware (/Linux/lib/firmware/intel/vpu, else the one on the boot volume) is loaded and started (power-up, MMU, boot, ready message), its interrupt is an MSI to this core, and from then
    // on the executor runs jobs on it and the desktop loop services it. On Meteor, Arrow and Lunar Lake a test multiplication is compiled and run, and if it is right the assistant
    // multiplies on the NPU. None of it has run on a real NPU yet: the test decides (-DTCOS_INTEL_NPU=OFF leaves it out).
    UniquePointer<hardware::PciMsi> npu_msi;
    int32_t npu_io_device = -1;
    bool npu_msi_working = false;
    ByteBuffer npu_firmware(shared_allocator);                      // the image: read again at every boot of the NPU, so it lives as long as the device
    if (clock_ok && paging_ok && system_npu.intel_present()) {
      FixedString<48> npu_firmware_name;
      if (!hardware::intel_npu_read_firmware(explorer_files.file_system(), shared_allocator, system_npu.intel_platform().ip, npu_firmware, &npu_firmware_name)) {
        Entry(Level::Info, "NPU").text("no firmware in /Linux/lib/firmware/intel/vpu or /EFI/firmware/intel/vpu; the NPU stays off");
      } else {
        const hardware::PciAddress npu_address = system_npu.intel_address();
        const uint32_t npu_apic_id = kernel::running() ? kernel::apic::this_apic_id() : 0xFFFF;
        if (npu_apic_id <= 0xFF) {
          npu_io_device = attach_device_interrupt(kernel::kVectorIntelNpu, "intel-npu", &on_intel_npu_interrupt, nullptr);
          npu_msi = UniquePointer<hardware::PciMsi>::make(shared_allocator, pci);
          npu_msi_working = npu_msi && npu_msi->enable(npu_address, 0xFEE00000u | (npu_apic_id << 12), kernel::kVectorIntelNpu);
          if (!npu_msi_working) {
            npu_msi = UniquePointer<hardware::PciMsi>();
            detach_device_interrupt(kernel::kVectorIntelNpu, &npu_io_device);
          }
        }
        hardware::IntelNpuExecutor::Config npu_config;
        npu_config.clock = &clock;
        npu_config.wall_clock_us = &wall_clock_microseconds;
        npu_config.interrupts = npu_msi_working;
        const hardware::IntelNpuDeviceError npu_error = system_npu.start_intel_device(pci, &register_mapper, shared_allocator, npu_firmware.view(), wall_clock_microseconds(nullptr), npu_config);
        if (npu_error == hardware::IntelNpuDeviceError::None) {
          Entry(system_npu.npu().computes_in_hardware() ? Level::Ok : Level::Warning, "NPU")
              .text("firmware ").text(npu_firmware_name.c_str()).text(npu_msi_working ? " (interrupts: MSI): " : " (interrupts: polled): ").text(system_npu.description());
        } else {
          Entry(Level::Warning, "NPU").text("could not start the firmware: ").text(hardware::intel_npu_device_error_name(npu_error));
          npu_msi = UniquePointer<hardware::PciMsi>();
          npu_msi_working = false;
          detach_device_interrupt(kernel::kVectorIntelNpu, &npu_io_device);
        }
      }
    }
#endif
    // The Wi-Fi adapters on the PCI and USB buses, by their IDs (WifiAdapterCatalog: Intel, Realtek, MediaTek, Qualcomm and Broadcom), listed in the boot log. Only IDs are
    // read. Each one's chip driver is started too (identification, firmware from /firmware, as far as its family goes; nothing joins a network).
    // None of them has run on a real adapter. The Intel 9000 series is left to its own driver (TCOS_INTEL_WIFI, below).
    hardware::DetectedWifiAdapter wifi_adapters[8];
    const uint32_t wifi_adapter_count = hardware::find_wifi_adapters(&pci, &usb, ArrayView<hardware::DetectedWifiAdapter>(wifi_adapters));
#ifdef TCOS_WIFI_CHIPS
    UniquePointer<hardware::WifiChipSlot> wifi_chips[8];
    hardware::FileSystemFirmwareSource wifi_chip_firmware(explorer_files.file_system(), shared_allocator);
#endif
    for (uint32_t i = 0; i < wifi_adapter_count && i < 8; ++i) {
      const hardware::WifiAdapterModel& m = *wifi_adapters[i].model;
      Entry e(Level::Info, "Wi-Fi");
      e.text(hardware::wifi_vendor_name(m.vendor)).text(" ").text(m.chip).text(" (").text(m.product).text("), ").text(hardware::wifi_standard_name(m.standard)).text(", ")
          .text(hardware::wifi_bus_name(m.bus)).text(" ").hex(m.vendor_id).text(":").hex(m.device_id).text(", driver family ").text(hardware::wifi_driver_family_name(m.family));
#ifdef TCOS_WIFI_CHIPS
      if (m.family == hardware::WifiDriverFamily::IwlMvm9000 || !clock_ok || !paging_ok) continue;
      wifi_chips[i] = UniquePointer<hardware::WifiChipSlot>::make(shared_allocator, shared_allocator);
      if (!wifi_chips[i]) continue;
      hardware::WifiChipSlot::Inputs chip_inputs;
      chip_inputs.pci = &pci;
      chip_inputs.mapper = &register_mapper;
      chip_inputs.usb = &usb;
      const hardware::WifiChipResult result = wifi_chips[i]->start(wifi_adapters[i], chip_inputs, wifi_chip_firmware);
      const hardware::IWifiChip* chip = wifi_chips[i]->chip();
      Entry c(result == hardware::WifiChipResult::Ok ? Level::Ok : Level::Warning, "Wi-Fi");
      c.text(m.chip).text(": ");
      if (!chip) {
        c.text("no chip driver for this family yet");
        continue;
      }
      c.text(hardware::wifi_chip_state_name(chip->state())).text(", chip ").hex(chip->identity().chip_id).text(" rev ").dec(chip->identity().revision);
      if (chip->firmware_name()[0]) c.text(", firmware ").text(chip->firmware_name());
      if (chip->identity().firmware_version[0]) c.text(" (").text(chip->identity().firmware_version).text(")");
      c.text(": ").text(hardware::wifi_chip_result_name(result));
      if (chip->message()[0]) c.text(" - ").text(chip->message());
#endif
    }
#ifdef TCOS_INTEL_WIFI
    // The Intel Wireless-AC 9560 (and the rest of the 9000 series) as a network interface: the firmware from /firmware is started, and the card then scans and joins networks through the
    // Wi-Fi window; its network stack gets an address (DHCP) whenever it is joined. None of it has run on a real card yet.
    UniquePointer<hardware::PciMsi> wifi_msi;                       // the card's MSI, when the machine delivers it
    int32_t wifi_io_device = -1;
    if (clock_ok && paging_ok) {
      hardware::FileSystemFirmwareSource wifi_firmware(explorer_files.file_system(), shared_allocator);
      for (uint32_t i = 0; i < pci.device_count(); ++i) {
        hardware::PciDeviceInfo d;
        if (!pci.pci_device(i, &d) || !hardware::IwlDriver::supports(d)) continue;
        if (!smb_random.ready()) smb_random.initialize();
        hardware::IwlWirelessInterface::Inputs wifi_inputs;
        wifi_inputs.pci = &pci;
        wifi_inputs.device = d;
        wifi_inputs.mapper = &register_mapper;
        wifi_inputs.firmware = &wifi_firmware;
        wifi_inputs.allocator = &shared_allocator;
        wifi_inputs.clock = &clock;
        wifi_inputs.random = &smb_random;
        UniquePointer<hardware::IwlWirelessInterface> wifi = UniquePointer<hardware::IwlWirelessInterface>::make(shared_allocator, wifi_inputs);
        if (!wifi) break;
        if (wifi->initialize()) {
          hardware::IwlWirelessInterface* radio = wifi.get();
          const hardware::MacAddress mac = radio->mac_address();
          // MSI: the handler, then the message to the core that runs this; kept only if the answer to a command of the card interrupts. Else the card is polled, as before.
          const uint32_t wifi_apic_id = kernel::running() ? kernel::apic::this_apic_id() : 0xFFFF;
          if (wifi_apic_id <= 0xFF) {
            wifi_io_device = attach_device_interrupt(kernel::kVectorWifi, "intel-wifi", &on_wifi_interrupt, radio);
            wifi_msi = UniquePointer<hardware::PciMsi>::make(shared_allocator, pci);
            bool interrupts = wifi_msi && wifi_msi->enable(d.address, 0xFEE00000u | (wifi_apic_id << 12), kernel::kVectorWifi) && radio->use_interrupts(true) && radio->verify_interrupts();
            if (!interrupts) {
              radio->use_interrupts(false);
              wifi_msi = UniquePointer<hardware::PciMsi>();
              detach_device_interrupt(kernel::kVectorWifi, &wifi_io_device);
            }
            Entry(interrupts ? Level::Ok : Level::Info, "Wi-Fi").text(interrupts ? "interrupts: MSI" : "no interrupt from the card: polled");
          }
          stacks.stop_service();                                       // (a stack for it; the others keep theirs)
          if (network.adopt(util::move(wifi)) && stacks.add(*radio)) {
            Entry e(Level::Ok, "Wi-Fi");
            e.text("Intel Wireless-AC ").text(radio->driver().firmware_name()).text(", ");
            for (int b2 = 0; b2 < 6; ++b2) e.hex2(mac.bytes[b2]).text(b2 < 5 ? ":" : "");
            e.text(", ready to scan");
          } else {
            Entry(Level::Warning, "Wi-Fi").text("could not add the Intel Wireless-AC to the network interfaces");
          }
          stacks.start_service();
        } else {
          Entry(Level::Warning, "Wi-Fi").text("Intel Wireless-AC not started: ").text(wifi->failure());
        }
        break;
      }
    }
#endif
#ifdef TCOS_BLUETOOTH
    // The Bluetooth controllers on the USB ports (the Intel one on the Wireless-AC 9560 among them): its firmware, /firmware/ibt-*.sfi (the name without Linux's intel/ directory), is
    // loaded and the controller brought up. Nothing is scanned, paired or connected. None of it has run on a real controller yet.
    struct BluetoothFirmwareFiles final : hardware::IBluetoothFirmwareSource {
      hardware::FileSystemFirmwareSource files;
      BluetoothFirmwareFiles(filesystem::IFileSystem& file_system, allocators::IAllocator& allocator) : files(file_system, allocator) {}
      bool read(const char* name, ByteBuffer& out) override {
        const char prefix[] = "intel/";
        uint32_t skip = 0;
        while (prefix[skip] && name[skip] == prefix[skip]) ++skip;
        return files.read(name + (prefix[skip] ? 0 : skip), out);
      }
    } bluetooth_files(explorer_files.file_system(), shared_allocator);
    hardware::FileBluetoothBonds bluetooth_bonds(explorer_files.file_system(), shared_allocator);
    if (!smb_random.ready()) smb_random.initialize();
    UniquePointer<hardware::BluetoothService> bluetooth = UniquePointer<hardware::BluetoothService>::make(shared_allocator, &usb, &bluetooth_files, shared_allocator, smb_random.ready() ? &smb_random : nullptr, &bluetooth_bonds);
    uint32_t bluetooth_bonds_saved = 0;
    UniquePointer<SystemBluetoothDetails> bluetooth_details;
    if (bluetooth && paging_ok) {
      bluetooth_details = UniquePointer<SystemBluetoothDetails>::make(shared_allocator, *bluetooth);      // (the window's view of it, and the pairing questions)
      inventory.set_bluetooth(bluetooth.get());
      bluetooth->add_profile(&bluetooth_hid);
      input.add_source(&bluetooth_hid);
      bluetooth->add_profile(&bluetooth_classic_hid);
      input.add_source(&bluetooth_classic_hid);
      bluetooth->start();
      bluetooth_bonds_saved = bluetooth->bonds().revision();
      for (uint32_t i = 0; i < bluetooth->count(); ++i) {
        const hardware::BluetoothService::Entry* e = bluetooth->entry(i);
        Entry log(e->state == hardware::BluetoothState::Ready ? Level::Ok : Level::Warning, "Bluetooth");
        if (e->state == hardware::BluetoothState::Ready) {
          const hardware::hci::BdAddr& a = e->controller->info().address;
          log.text("controller ");
          for (int b = 5; b >= 0; --b) log.hex2(a.b[b]).text(b > 0 ? ":" : "");
          log.text(", ready");
        } else {
          log.text("controller not started: ").text(e->message);
          if (e->firmware[0]) log.text(" (").text(e->firmware).text(")");
        }
      }
    }
#endif
#ifdef TCOS_THUNDERBOLT
    // The Thunderbolt / USB4 host interface: Thunderbolt 3 controllers through their own connection manager firmware (which the BIOS has to have started), USB4 ones through the
    // software connection manager and its policy (USB 3 and display tunnels at once). Devices that are connected are listed and announced on the desktop; none gets a PCIe tunnel,
    // which would give it access to memory, until the user allows it. On by default (-DTCOS_THUNDERBOLT=OFF leaves it out); the two USB4 controllers of an AMD Strix Halo machine have run with nothing plugged in, no device and no Thunderbolt 3 controller yet.
    // The controllers are found here and each is brought up on a thread of its own (one that does not answer takes two seconds to give up on): the desktop loop does the rest,
    // finish_thunderbolt(), once that has ended.
    ThunderboltController thunderbolt_controllers[kMostThunderboltControllers];
    uint32_t thunderbolt_count = 0;
    Usb4Approvals usb4_approvals;
    UniquePointer<desktop::ThunderboltPrompts> thunderbolt_prompts;   // (one for all of them: one question at a time)
    if (clock_ok && paging_ok) {
      for (uint32_t i = 0; i < pci.device_count(); ++i) {
        hardware::PciDeviceInfo d;
        if (!pci.pci_device(i, &d) || !hardware::ThunderboltDriver::supports(d)) continue;
        if (thunderbolt_count == kMostThunderboltControllers) {
          Entry(Level::Warning, "Thunderbolt").text("more than ").dec(kMostThunderboltControllers).text(" controllers: the others stay off");
          break;
        }
        ThunderboltController& tb = thunderbolt_controllers[thunderbolt_count];
        tb.address = d.address;
        tb.vector = static_cast<uint8_t>(kernel::kVectorThunderboltFirst + 2 * thunderbolt_count);
        ++thunderbolt_count;
        hardware::ThunderboltDriver::Config thunderbolt_config;
#ifdef TCOS_THUNDERBOLT_START_FIRMWARE
        thunderbolt_config.start_firmware = true;
#endif
        tb.driver = UniquePointer<hardware::ThunderboltDriver>::make(shared_allocator, shared_allocator, thunderbolt_config);
        if (tb.driver && tb.driver->attach(pci, d, register_mapper)) tb.startup = UniquePointer<hardware::ThunderboltStartup>::make(shared_allocator, *tb.driver);
        if (tb.startup) {
          tb.startup->begin();
        } else {
          Entry e(Level::Warning, "Thunderbolt");
          thunderbolt_entry(e, tb).text(tb.driver && tb.driver->model() ? tb.driver->model()->name : "controller").text(" not started: its registers cannot be reached, or memory ran out");
          tb.driver = UniquePointer<hardware::ThunderboltDriver>();
        }
      }
    }
    // The part of the start that involves the rest of the system: interrupts, networking, the policy and its questions. True if the controller is up.
    auto finish_thunderbolt = [&](ThunderboltController& tb) -> bool {
      const hardware::ThunderboltDriver::Outcome outcome = tb.startup->finish();
      tb.startup = UniquePointer<hardware::ThunderboltStartup>();
      if (outcome != hardware::ThunderboltDriver::Outcome::Started) {
        Entry e(Level::Warning, "Thunderbolt");
        thunderbolt_entry(e, tb).text(tb.driver->model() ? tb.driver->model()->name : "controller").text(" not started: ").text(tb.driver->message());
        tb.driver = UniquePointer<hardware::ThunderboltDriver>();
        return false;
      }
      if (!smb_random.ready()) smb_random.initialize();
      tb.keys = UniquePointer<hardware::FileTbKeyStore>::make(shared_allocator, explorer_files.file_system(), shared_allocator);
      if (tb.keys && tb.driver->icm()) tb.driver->icm()->set_secure(&smb_random, tb.keys.get());
      // MSI-X first (the first entry of the table carries the control channel's rings), then MSI: the handler, then the message to the core that runs this. Kept only if an interrupt
      // arrives for a request of the controller.
      const uint32_t tb_apic_id = kernel::running() ? kernel::apic::this_apic_id() : 0xFFFF;
      const uint8_t data_vector = static_cast<uint8_t>(tb.vector + 1);
      if (tb_apic_id <= 0xFF) {
        tb.io_device = kernel::register_io_device("thunderbolt", static_cast<int32_t>(kernel::current_core()));
        kernel::set_device_interrupt_handler(tb.vector, tb.io_device, &on_thunderbolt_interrupt, tb.driver.get());
        auto check_interrupt = [&]() {
          const uint32_t before = tb.driver->interrupts();
          tb.driver->probe_control();
          hardware::delay_us(2000);
          return tb.driver->interrupts() != before;
        };
        tb.msix = UniquePointer<hardware::PciMsix>::make(shared_allocator, pci, register_mapper);
        kernel::set_device_interrupt_handler(data_vector, tb.io_device, &on_thunderbolt_interrupt, tb.driver.get());
        const uint8_t tb_vectors[2] = {tb.vector, data_vector};     // (entry 0: the control channel, entry 1: the data rings)
        if (tb.msix && tb.msix->enable(tb.address, tb_vectors, 2, tb_apic_id) && tb.driver->use_interrupts(true, 0, 1)) tb.msi_working = check_interrupt();
        if (!tb.msi_working) {
          tb.driver->use_interrupts(false);
          tb.msix = UniquePointer<hardware::PciMsix>();
          tb.msi = UniquePointer<hardware::PciMsi>::make(shared_allocator, pci);
          if (tb.msi && tb.msi->enable(tb.address, 0xFEE00000u | (tb_apic_id << 12), tb.vector) && tb.driver->use_interrupts(true)) tb.msi_working = check_interrupt();
        }
        if (!tb.msi_working) {
          tb.driver->use_interrupts(false);
          tb.msi = UniquePointer<hardware::PciMsi>();
          kernel::set_device_interrupt_handler(tb.vector, tb.io_device, nullptr, nullptr);
          kernel::set_device_interrupt_handler(data_vector, tb.io_device, nullptr, nullptr);
          kernel::unregister_io_device(tb.io_device);
          tb.io_device = -1;
        } else {
          kernel::set_io_device_retarget(tb.io_device, &retarget_thunderbolt_interrupt, &tb.route);
        }
      }
      // networking to another host: offered in our properties, an interface for the network stack that gets an address when the cable's other end answers
      if (tb.driver->xdomain_host()) tb.net = UniquePointer<hardware::ThunderboltNet>::make(shared_allocator, *tb.driver->xdomain_host(), shared_allocator, smb_random);
      if (tb.net && tb.driver->xdomain_host()->offer_network(hardware::ThunderboltNet::offered_flags(hardware::ThunderboltNet::Config())) && tb.net->initialize()) {
        UniquePointer<hardware::ThunderboltNetLink> link = UniquePointer<hardware::ThunderboltNetLink>::make(shared_allocator, tb.net.get());
        hardware::ThunderboltNetLink* raw = link.get();
        if (link && network.adopt(util::move(link))) {
          tb.link = raw;                         // (from here on the list has it: it is told when the connection goes)
          (void)stacks.add(*raw);                // (a stack may join while the others run; without room for one the interface is only listed)
        }
        stacks.start_service();   // (if this is the first: else it runs already)
      }
      Entry e(Level::Ok, "Thunderbolt");
      thunderbolt_entry(e, tb).text(tb.driver->model()->name).text(tb.msix ? " (MSI-X)" : tb.msi_working ? " (MSI)" : " (polled)");
      if (tb.driver->leftover_rings() != 0) e.text(", ").dec(tb.driver->leftover_rings()).text(" ring(s) of the firmware stopped");
      if (tb.driver->icm()) {
        e.text(", security level ").dec(static_cast<uint32_t>(tb.driver->icm()->security_level())).text(", firmware ").dec(tb.driver->icm()->driver_ready().rom_version).text(".").dec(tb.driver->icm()->driver_ready().ram_version);
      } else if (tb.driver->usb4()) {
        // the connection manager is ours: the routers found, and tunnels left by the BIOS that were switched off
        e.text(", software connection manager: ").dec(tb.driver->usb4()->present_count()).text(" router(s)");
        if (tb.driver->usb4()->preboot_tunnels_closed()) e.text(", ").dec(tb.driver->usb4()->preboot_tunnels_closed()).text(" tunnel(s) of the BIOS closed");
        e.text("; no PCIe tunnel is made until one is approved");
        tb.approved = UniquePointer<hardware::FileUsb4ApprovalStore>::make(shared_allocator, explorer_files.file_system(), shared_allocator);
        tb.policy = UniquePointer<hardware::Usb4Policy>::make(shared_allocator, *tb.driver->usb4(), tb.approved.get());
        if (tb.policy) (void)usb4_approvals.policies.add(*tb.policy);   // (as much room as there are controllers)
        if (tb.policy && !thunderbolt_prompts) thunderbolt_prompts = UniquePointer<desktop::ThunderboltPrompts>::make(shared_allocator, shared_allocator, desktop.windows(), usb4_approvals);
      }
      return true;
    };
#endif
#ifdef TCOS_AMD_VEGAM
    // The Radeon RX Vega M of a Kaby Lake-G machine: the memory controller with its GART, the interrupt ring, the engines' microcode through the SMC, the graphics engine with
    // its compute queues and the SDMA engines (in the order of the Linux driver, before the video engine, which needs the memory controller), and, if the card drives the display
    // the firmware set up, the OS's own framebuffer in its memory. None of it has run on a real card yet.
    if (clock_ok && paging_ok) {
      for (uint32_t i = 0; i < pci.device_count(); ++i) {
        hardware::PciDeviceInfo d;
        if (!pci.pci_device(i, &d) || d.vendor_id != hardware::AmdGpu::kPciVendor || !hardware::amd_uvd6_firmware_name(d.device_id)) continue;
        constexpr uint16_t kPciCommand = 0x04;
        const uint32_t command = pci.read32(d.address, kPciCommand) & 0xFFFF;   // (not the status bits above, which clear when written)
        pci.write32(d.address, kPciCommand, command | (1u << 1) | (1u << 2));   // memory space and bus mastering: the card writes its interrupt ring
        hardware::MmioRegion registers_window, doorbells;
        const uint64_t registers_base = pci.memory_bar(d.address, 5), doorbell_base = pci.memory_bar(d.address, 2), aperture_base = pci.memory_bar(d.address, 0);
        uint64_t aperture_bytes = 0;
        if (!registers_base || !doorbell_base || !aperture_base || !bar_sizer.bar_size(d.address, 0, &aperture_bytes) ||
            !register_mapper.map_registers(registers_base, hardware::kAmdGmc8RegisterBytes, &registers_window) || !register_mapper.map_registers(doorbell_base, 0x10000, &doorbells)) {
          Entry(Level::Warning, "Vega M").text("not started - the card's BARs cannot be mapped");
          break;
        }
        hardware::MmioVcnRegisters vega_registers(registers_window);
        ByteBuffer vbios_image(shared_allocator);   // (AmdVegaM keeps its own copy)
        hardware::AmdGpu* display = system_gpu.amd_gpu();
        hardware::PciAddress display_location{};
        const bool drives_display = display && display->pci_location(&display_location) && display_location.bus == d.address.bus && display_location.device == d.address.device &&
                                    display_location.function == d.address.function;
        uint64_t largest = 0;
        for (uint32_t m = 0; drives_display && m < display->mode_count(); ++m) {
          hardware::DisplayMode mode;
          if (display->mode_info(m, &mode)) largest = largest > (uint64_t{mode.width} + 64) * 4 * mode.height ? largest : (uint64_t{mode.width} + 64) * 4 * mode.height;
        }
        vega_m = UniquePointer<hardware::AmdVegaM>::make(shared_allocator, shared_allocator);
        if (!vega_m) break;
        hardware::AmdVegaM::Inputs inputs;
        inputs.registers = &vega_registers;
        inputs.clock = &clock;
        inputs.file_system = &explorer_files.file_system();
        inputs.allocator = &shared_allocator;
        inputs.mapper = &register_mapper;
        inputs.device_id = d.device_id;
        inputs.aperture_physical = aperture_base;
        inputs.aperture_bytes = aperture_bytes;
        inputs.doorbells = doorbells;
        inputs.max_framebuffer_bytes = largest;
        inputs.output_framebuffer_bytes = 16ull << 20;     // room for the picture of one external output that light_up() lights (1920x1200 at most)
        inputs.draw_area_bytes = 32ull << 20;              // room for the data of one draw of the 3D device (a target of 400x300 and its planes need about 10 MiB)
        // The full reset of the card as the last resort when an engine will not come back from its soft reset. This OS cannot POST a card afterwards (no AtomBIOS interpreter), so the
        // card would stay down and whatever it shows would go dark: only allowed when the card does not drive the display.
        inputs.pci = &pci;
        inputs.pci_address = d.address;
        inputs.allow_asic_reset = !drives_display;
        if (inputs.allow_asic_reset) {
          // The card's video BIOS, for the POST after a reset: the ACPI ATRM method, the ACPI VFCT table, the expansion ROM, the ROM registers (not read when a reset is not allowed:
          // nothing would use it). The ATRM method is AML of the machine's tables, so they are loaded into an interpreter of their own for the look (it is gone again afterwards).
          hardware::AcpiTables vfct_tables(st);
          hardware::SystemAcpiHost atrm_host(&pci, paging_ok ? &mmio : nullptr);
          acpi::AmlInterpreter atrm_aml(shared_allocator, atrm_host);
          hardware::AmdVbios::Sources sources;
          if (vfct_tables.initialize()) {
            sources.vfct = vfct_tables.find("VFCT");
            const ConstByteView dsdt = vfct_tables.dsdt();
            if (!dsdt.empty()) atrm_aml.load_table(dsdt);
            for (uint32_t n = 0; n < 32; ++n) {
              const ConstByteView ssdt = vfct_tables.find_nth("SSDT", n);
              if (ssdt.empty()) break;
              atrm_aml.load_table(ssdt);
            }
            sources.aml = &atrm_aml;
          }
          sources.pci = &pci;
          sources.mapper = &register_mapper;
          sources.registers = &vega_registers;
          sources.allocator = &shared_allocator;
          sources.bar0_physical = aperture_base;
          sources.bar0_bytes = aperture_bytes;
          sources.function = d.address;
          sources.vendor_id = d.vendor_id;
          sources.device_id = d.device_id;
          const hardware::AmdVbios::Source found = hardware::AmdVbios::find(sources, &vbios_image);
          if (found != hardware::AmdVbios::Source::None) {
            inputs.vbios = vbios_image.view();
            Entry(Level::Ok, "Vega M").text("video BIOS: ").dec(vbios_image.size()).text(" bytes from ").text(hardware::AmdVbios::source_name(found));
          } else {
            Entry(Level::Info, "Vega M").text("video BIOS: not found (a card reset could not be POSTed)");
          }
        }
        inputs.auto_recover = true;   // an engine that hung or faulted is reset from the desktop loop (service_interrupts), a few times at most
        // MSI first, as the driver does (the interrupt ring is told it is on): the handler, then the message, to the core that runs this.
        const uint32_t apic_id = kernel::running() ? kernel::apic::this_apic_id() : 0xFFFF;
        if (apic_id <= 0xFF) {
          vega_io_device = attach_device_interrupt(kernel::kVectorAmdVegaM, "amd-vega-m", &on_vega_interrupt, nullptr);
          vega_msi = UniquePointer<hardware::PciMsi>::make(shared_allocator, pci);
          if (vega_msi && vega_msi->enable(d.address, 0xFEE00000u | (apic_id << 12), kernel::kVectorAmdVegaM)) {
            inputs.msi = true;
          } else {
            vega_msi = UniquePointer<hardware::PciMsi>();
            detach_device_interrupt(kernel::kVectorAmdVegaM, &vega_io_device);
          }
        }
        const bool up = vega_m->bring_up(inputs);
        Entry(up ? Level::Ok : Level::Warning, "Vega M").text(up ? "started: " : "not started - ").text(vega_m->status());
        if (up) {
          const uint32_t connected = vega_m->connected_pins();
          if (connected == 0) {
            Entry(Level::Info, "Vega M").text("hot plug: no display on the outputs watched");
          } else {
            Entry(Level::Info, "Vega M").text("hot plug: display on output(s)");
            for (uint32_t pin = 0; pin < 6; ++pin) {
              if (!(connected >> pin & 1)) continue;
              const hardware::AtomConnectors::Connector* connector = hardware::AtomConnectors::find_pin(vega_m->connectors(), pin);
              if (connector) {
                char connector_name[16];
                hardware::AtomConnectors::name(*connector, ArrayView<char>(connector_name, sizeof connector_name));
                FixedString<64> monitor;
                if (describe_vega_monitor(*vega_m, *connector, shared_allocator, &monitor)) Entry(Level::Info, "Vega M").text("  ").text(connector_name).text(": ").text(monitor.c_str());
                else Entry(Level::Info, "Vega M").text("  ").text(connector_name);
                // lit with the mode the monitor prefers and a test picture (the desktop is not drawn on it)
                hardware::AmdVegaM::LightUp lit;
                if (vega_m->light_up(*connector, 0xFF, &lit)) {
                  vega_lit_crtc[pin] = lit.crtc;
                  Entry(Level::Ok, "Vega M").text("  ").text(connector_name).text(" lit: ").dec(lit.width).text("x").dec(lit.height);
                } else {
                  Entry(Level::Warning, "Vega M").text("  ").text(connector_name).text(" not lit (step ").dec(static_cast<uint32_t>(lit.failed)).text(", mode set stage ").dec(static_cast<uint32_t>(lit.set.failed)).text(")");
                }
              } else {
                Entry(Level::Info, "Vega M").text("  output ").dec(pin + 1);
              }
            }
          }
          // The audio endpoints with a port (how many displays could have sound), and the outputs that carry audio and have a display: which endpoint serves which output is not fixed.
          const uint32_t audio_mask = vega_m->audio_pins_connected();
          uint32_t audio_count = 0;
          for (uint32_t pin = 0; pin < hardware::AmdVegaM::kAudioPins; ++pin) audio_count += audio_mask >> pin & 1;
          Entry(Level::Info, "Vega M").text("audio: ").dec(audio_count).text(" of ").dec(hardware::AmdVegaM::kAudioPins).text(" endpoints with a port");
          hardware::AtomConnectors::Connector audio_outputs[hardware::AtomConnectors::kMaxConnectors];
          const uint32_t audio_output_count = vega_m->audio_outputs(audio_outputs, hardware::AtomConnectors::kMaxConnectors);
          for (uint32_t i = 0; i < audio_output_count; ++i) {
            char connector_name[16];
            hardware::AtomConnectors::name(audio_outputs[i], ArrayView<char>(connector_name, sizeof connector_name));
            Entry(Level::Info, "Vega M").text("  audio output with a display: ").text(connector_name);
          }
        }
        if (up && vega_msi) {
          // Try it out, as virtio-gpu does: a copy through the SDMA engine ends with a trap, which must come back as an interrupt. If it does not, polling stays.
          const uint32_t before = __atomic_load_n(&g_vega_interrupts, __ATOMIC_ACQUIRE);
          const uint8_t probe[16] = {};
          vega_m->upload(ConstByteView(probe, sizeof(probe)), 0);
          for (int wait = 0; wait < 50 && __atomic_load_n(&g_vega_interrupts, __ATOMIC_ACQUIRE) == before; ++wait) hardware::delay_us(100);
          vega_msi_working = __atomic_load_n(&g_vega_interrupts, __ATOMIC_ACQUIRE) != before;
          vega_m->service_interrupts();
          Entry(vega_msi_working ? Level::Ok : Level::Warning, "Vega M").text(vega_msi_working ? "interrupts: MSI wakes the CPU" : "interrupts: MSI did not arrive; the interrupt ring is polled");
          if (!vega_msi_working) {
            vega_msi = UniquePointer<hardware::PciMsi>();
            detach_device_interrupt(kernel::kVectorAmdVegaM, &vega_io_device);
          }
        }
        if (!up) {
          vega_msi = UniquePointer<hardware::PciMsi>();
          detach_device_interrupt(kernel::kVectorAmdVegaM, &vega_io_device);
          vega_m = UniquePointer<hardware::AmdVegaM>();
        } else if (drives_display) {
          display->set_native_display(vega_m.get());
          Entry(display->native_scanout() ? Level::Ok : Level::Info, "Vega M").text(display->native_scanout() ? "display: own framebuffer in video memory (DCE 11.2)" : "display: the firmware's framebuffer stays (the CRTC does not show it as expected)");
        } else {
          Entry(Level::Info, "Vega M").text("display: the card does not drive the display the firmware set up");
        }
        if (up) {
          // 3D on the card: its graphics engine as a render node of its own (the display is another GPU's, or the firmware's), tried with the same self-tests as the other back ends, then
          // a Direct3D adapter if it draws the Direct3D triangle. The desktop's own renderer does not use it: each draw is a round trip to the card (graphics/Graphics3D/Vega).
          vega_node = UniquePointer<graphics::RenderNode>::make(shared_allocator, nullptr, nullptr, nullptr, shared_allocator, true, nullptr, false, vega_m.get());
          if (vega_node && vega_node->accelerated()) {
            graphics::DxgFallback vega_why;
            bool vega_fell_back = false;
            if (graphics::register_dxg_node(dxg_kernel, *vega_node, shared_allocator, false, &vega_fell_back, &vega_why)) {
              ++dxg_adapters;
              Entry(Level::Ok, "Vega M").text("3D: the graphics engine is a Direct3D adapter (each draw is a round trip to the card)");
            } else {
              Entry(Level::Warning, "Vega M").text("3D: the graphics engine failed the Direct3D self-test, step ").text(vega_why.step).text(vega_why.picture_wrong ? " (the picture was wrong)" : "");
              vega_node = UniquePointer<graphics::RenderNode>();
            }
          } else {
            Entry(Level::Info, "Vega M").text("3D: not used - ").text(vega_node ? vega_node->software_reason() : "out of memory");
            vega_node = UniquePointer<graphics::RenderNode>();
          }
        }
        break;
      }
    }
#endif
    // Microcode the video engines need, from /firmware on the root volume (AMD VCN 1: Ryzen 2000/3000 "Raven" APUs). Only read and checked here; no engine is
    // started with it yet.
    for (uint32_t i = 0; i < video_codecs.count(); ++i) {
      hardware::IVideoCodecDevice& firmware_device = *video_codecs.at(i);
      const bool loaded = firmware_device.load_firmware(explorer_files.file_system());
      if (firmware_device.firmware_status()[0]) Entry(loaded ? Level::Ok : Level::Warning, "Firmware").text(firmware_device.name()).text(": ").text(firmware_device.firmware_status());
    }
    // With the microcode read, work out (from reads of the card and of the firmware's display buffer) where each engine's memory would go. Nothing is written to
    // a card and no engine is started; the block is only mapped.
    hardware::VideoEngineEnvironment engine_environment;
    engine_environment.mapper = paging_ok ? &register_mapper : nullptr;
    if (gpu) gpu->framebuffer_range(&engine_environment.framebuffer_base, &engine_environment.framebuffer_bytes);
    if (hardware::AmdGpu* amd = system_gpu.amd_gpu()) engine_environment.reserved_tail_bytes = amd->reserved_video_memory();
    for (uint32_t i = 0; i < video_codecs.count(); ++i) {
      hardware::IVideoCodecDevice& planned_device = *video_codecs.at(i);
      const bool planned = planned_device.plan_engine(engine_environment);
      if (planned_device.plan_status()[0]) Entry(planned ? Level::Ok : Level::Warning, "Firmware").text(planned_device.name()).text(": ").text(planned_device.plan_status());
    }
    // The graphics engine of a graphics 11.5 APU (Strix Halo): its firmware loaded through the PSP and the RLC started, as amdgpu does. The firmware's
    // framebuffer is kept out of the memory the PSP is given. Set false to leave the engine to the firmware (off).
    constexpr bool kStartAmdGraphics = true;
    if (kStartAmdGraphics && clock_ok && paging_ok) {
      uint64_t fb_base = 0, fb_bytes = 0;
      if (gpu) gpu->framebuffer_range(&fb_base, &fb_bytes);
      const hardware::SystemVideoCodecs::AmdGfx11Start gfx = video_codecs.start_amd_gfx11(explorer_files.file_system(), fb_base, fb_bytes, &clock);
      if (gfx.tried) {
        const hardware::AmdGfx11Device::Report& r = gfx.report;
        const bool up = r.step == hardware::AmdGfx11Device::Step::Done;
        Entry e(up ? Level::Ok : Level::Warning, "GPU");
        e.text("graphics engine: ");
        if (gfx.skipped[0] && r.step == hardware::AmdGfx11Device::Step::None) {
          e.text("not started: ").text(gfx.skipped);
          if (r.image[0]) e.text(" (").text(r.image).text(")");
        } else {
          e.text(up ? "running" : "stopped at ").text(up ? "" : hardware::AmdGfx11Device::step_name(r.step));
          if (!up) e.text(" (").text(hardware::amd_psp_error_name(r.error)).text(", PSP status ").hex(r.psp_status).text(r.image[0] ? ", " : "").text(r.image).text(")");
          e.text("; trusted OS sign of life ").hex(r.sos_version).text(", TMR ").dec(r.tmr_bytes >> 10).text(" KiB at ").hex(r.tmr_mc);
          e.text(", ").dec(r.images).text(" images, SMU ").hex(r.smu_response).text(", RLC ").hex(r.bootload_status).text(", CP ").hex(r.cp_stat).text(", ").dec(r.microseconds / 1000).text(" ms");
          e.text("; window ").dec(gfx.window_offset >> 20).text("+").dec(gfx.window_bytes >> 20).text(" of ").dec(gfx.carve_out_bytes >> 20).text(" MiB");
          if (up) {
            Entry im(gfx.images_bytes ? Level::Ok : Level::Warning, "GPU");
            if (gfx.images_bytes) im.text("images in video memory: ").dec(gfx.images_offset >> 20).text("+").dec(gfx.images_bytes >> 20).text(" MiB of the carve-out, write-back (")
                                      .dec(hardware::SystemVideoCodecs::kImageProbeBytes >> 20).text(" MiB written and read in ").dec(gfx.images_probe_us).text(" us)");
            else im.text("images not in video memory: ").text(gfx.images_skipped).text(" (").dec(gfx.images_probe_us).text(" us)");
          }
        }
        // The memory hub, as the firmware left it and afterwards (a fault the PSP's reads caused shows here).
        auto hub = [](Entry& h, const char* when, const hardware::AmdVmHubState& m) {
          h.text(when).text(": L1 ").hex(m.l1_tlb_cntl).text(" L2 ").hex(m.l2_cntl).text(" ctx0 ").hex(m.context0_cntl).text(" aperture ").hex(m.aperture_low);
          h.text("-").hex(m.aperture_high).text(" fault ").hex(m.fault_status).text(" at ").hex(m.fault_addr_hi).text(":").hex(m.fault_addr_lo);
          h.text(" engine 17 ack ").hex(m.invalidate_ack);
        };
        if (r.step != hardware::AmdGfx11Device::Step::None && r.step != hardware::AmdGfx11Device::Step::Blocks) {
          Entry m(Level::Info, "GPU");
          m.text("PSP mailbox ").hex(r.psp_mailbox).text(", write pointer ").hex(r.psp_wptr);
          if (gfx.alias_checked) m.text("; window through BAR 0: ").dec(gfx.alias_cpu_to_bar).text("/1024 written, ").dec(gfx.alias_bar_to_cpu).text("/1024 read back");
          else m.text("; window not compared with BAR 0");
          Entry h(Level::Info, "GPU");
          hub(h, "memory hub before", r.hub_before);
          Entry h2(Level::Info, "GPU");
          hub(h2, "memory hub after", r.hub_after);
        }
        // The graphics hub and the kernel's rings: each ring test, what its target held, and where the engine's pointers ended.
        if (r.step >= hardware::AmdGfx11Device::Step::GraphicsHub) {
          Entry g(Level::Info, "GPU");
          hub(g, "graphics hub before", r.gfxhub_before);
          Entry g2(Level::Info, "GPU");
          hub(g2, "graphics hub after", r.gfxhub_after);
          auto ring = [&](const char* name, const hardware::AmdGfx11Rings::Status& s, bool reached, bool passed) {
            Entry rl(passed ? Level::Ok : Level::Warning, "GPU");
            rl.text(name);
            if (!reached) {
              rl.text(": not started");
              return;
            }
            rl.text(passed ? ": ring test passed in " : ": ring test failed after ").dec(s.microseconds).text(" us (target ").hex(s.value).text(")");
            rl.text("; read pointer ").dec(s.rptr).text(" (written back ").dec(s.written_back).text("), write pointer ").dec(s.wptr);
            rl.text(", GRBM_STATUS ").hex(s.grbm_status).text(", CP_STAT ").hex(s.cp_stat).text(", SDMA status ").hex(s.sdma_status);
            using Kick = hardware::AmdGfx11Rings::Status::Kick;
            rl.text("; moved by ").text(s.kick == Kick::Register ? "the register" : s.kick == Kick::Doorbell ? "the doorbell" : s.kick == Kick::Poll ? "write-pointer polling" : "nothing");
          };
          // The command processor's state (amdgpu's gfx_v11_0 hang dump), whether or not the test passed.
          auto cp = [&](const hardware::AmdGfx11Rings::Status& s) {
            Entry d(Level::Info, "GPU");
            d.text("CP: started ").hex(s.cp_stat_started).text(" PFP ip ").hex(s.pfp_ip).text("/").hex(s.pfp_ip_later).text(" ME ip ").hex(s.me_ip);
            d.text(" stalled ").hex(s.stalled1).text(" ").hex(s.stalled2).text(" ").hex(s.stalled3).text(" busy ").hex(s.busy);
            d.text(" CPF ").hex(s.cpf_status).text(" ").hex(s.cpf_busy).text(" error ").hex(s.gfx_error).text(" UTCL1 ").hex(s.cpf_utcl1);
            d.text(" poll ").hex(s.poll_cntl).text(" headers ").hex(s.pfp_header).text(" ").hex(s.me_header).text(" doorbell ").hex(s.doorbell_control);
            Entry d2(Level::Info, "GPU");
            d2.text("CP before the rings: CP_STAT ").hex(s.cp_stat_before).text(" CP_ME_CNTL ").hex(s.me_cntl_before).text("; ring 1 read pointer ").dec(s.ring1_rptr);
            d2.text("; gfx queues active ").hex(s.hqd_active);
          };
          // The MEC as the KIQ's test left it.
          auto mec = [&](const hardware::AmdGfx11Rings::Status& s) {
            Entry d(Level::Info, "GPU");
            d.text("MEC: ip ").hex(s.mec_ip).text(" header ").hex(s.mec_header).text(" CPC ").hex(s.cpc_status).text(" busy ").hex(s.cpc_busy);
            d.text(" stalled ").hex(s.cpc_stalled1).text(" CP_MEC_CNTL ").hex(s.mec_cntl).text(" poll ").hex(s.poll_cntl).text("; KIQ active ").hex(s.hqd_active);
            d.text(" doorbell ").hex(s.doorbell_control).text("; CP_STAT before ").hex(s.cp_stat_before).text(", once started ").hex(s.cp_stat_started);
          };
          using Step = hardware::AmdGfx11Device::Step;
          Entry bases(Level::Info, "GPU");
          bases.text("graphics register bases ").hex(r.gc_base0).text(", ").hex(r.gc_base1).text("; clear state ").dec(hardware::AmdGfx11Rings::clear_state_dwords()).text(" dwords");
          // The MES: which KIQ ran (the MES's pipe 1, or the MEC's when the MES did not come up), and how far the scheduler got.
          if (r.mes_tried) {
            using MesStep = hardware::AmdGfx11Rings::MesStep;
            using Kick = hardware::AmdGfx11Rings::Status::Kick;
            static constexpr const char* kMesSteps[] = {"not started", "firmware too old", "its KIQ's ring test", "mapping the scheduler queue",
                                                        "SET_HW_RESOURCES", "SET_HW_RESOURCES_1", "QUERY_SCHEDULER_STATUS", "SET_RESOURCES", "done"};
            const auto& m = r.mes;
            const uint32_t at = static_cast<uint32_t>(m.step);
            Entry me(r.mes_used ? Level::Ok : Level::Warning, "GPU");
            me.text(r.mes_used ? "MES: scheduling the kernel's queues, up in " : "MES: not used (failed at ").text(r.mes_used ? "" : at < 9 ? kMesSteps[at] : "?");
            if (!r.mes_used) me.text("; the MEC's KIQ instead), after ");
            me.dec(m.microseconds).text(" us; firmware ").hex(m.sched_version).text("/").hex(m.kiq_version).text(", CP_MES_CNTL ").hex(m.mes_cntl);
            me.text(", ip ").hex(m.sched_ip).text("/").hex(m.kiq_ip).text("; scheduler active ").hex(m.sched_active).text(" pointers ").dec(m.sched_rptr);
            me.text("/").dec(m.sched_wptr).text(", status ").dec(m.api_status).text(", fence ").dec(m.fence).text("; moved by ");
            me.text(m.kick == Kick::Register ? "the register" : m.kick == Kick::Doorbell ? "the doorbell" : m.kick == Kick::Poll ? "write-pointer polling" : "nothing");
            if (!r.mes_used) ring("MES KIQ", r.mes_kiq, true, r.mes.step != MesStep::KiqTest);
          }
          ring(r.mes_used ? "KIQ (MES pipe 1)" : "KIQ", r.kiq, r.step >= Step::KiqTest, r.step > Step::KiqTest);
          if (r.step >= Step::KiqTest) mec(r.kiq);
          ring("gfx ring 0", r.gfx, r.gfx_tested, r.gfx_tested && r.step != Step::GfxTest);
          if (r.step == Step::ComputeRing || r.compute_tested) {
            const auto& q = r.compute_load;
            Entry cm(q.q_active & 1 ? Level::Info : Level::Warning, "GPU");
            cm.text(r.mes_used ? "compute queue (MEC 1 pipe 0, mapped by the MES): active " : "compute queue (MEC 1 pipe 0, loaded through its registers): active ").hex(q.q_active).text(" base ").hex(q.q_base);
            cm.text(" control ").hex(q.q_control).text(" MQD ").hex(q.q_mqd).text(" pointers ").dec(q.q_rptr).text("/").dec(q.q_wptr);
          }
          ring("compute ring", r.compute, r.compute_tested, r.compute_tested && r.compute.value == hardware::AmdGfx11Rings::kTestValue);
          if (r.compute_tested) mec(r.compute);
          if (r.ib_tested) {
            const bool ok = r.ib.value == hardware::AmdGfx11Rings::kTestValue && r.ib.fence != 0;
            Entry ib(ok ? Level::Ok : Level::Warning, "GPU");
            ib.text("compute IB: ").text(ok ? "WRITE_DATA through an indirect buffer landed in " : "no answer after ").dec(r.ib.microseconds);
            ib.text(" us (target ").hex(r.ib.value).text(", fence ").dec(r.ib.fence).text(")");
          }
          if (r.dispatch_tested) {
            using R = hardware::AmdGfx11Rings;
            const bool ok = r.dispatch.mismatches == 0 && r.dispatch.fence != 0 && r.step != Step::Dispatch;
            Entry dl(ok ? Level::Ok : Level::Warning, "GPU");
            dl.text("compute dispatch: ").dec(R::kDispatchGroups * R::kDispatchThreads).text(" shader threads in ").dec(R::kDispatchGroups);
            dl.text(ok ? " workgroups wrote every value in " : " workgroups: ").dec(r.dispatch.microseconds).text(" us");
            if (!ok) dl.text(", ").dec(r.dispatch.mismatches).text(" wrong (first at ").dec(r.dispatch.first_mismatch).text("), out[0] ").hex(r.dispatch.value);
            dl.text("; fence ").dec(r.dispatch.fence).text(", GRBM_STATUS ").hex(r.dispatch.grbm_status).text(", CP_STAT ").hex(r.dispatch.cp_stat);
            if (!ok) mec(r.dispatch);
          }
          // Queues of processes through the MES: two address spaces, a compute queue in each.
          if (r.user_tried) {
            using UserStep = hardware::AmdGfx11Rings::UserStep;
            static constexpr const char* kUserSteps[] = {"not started", "no doorbell page", "memory", "the address spaces", "ADD_QUEUE",
                                                         "a ring test", "the dispatch", "keeping the processes apart", "the TLB flush",
                                                         "the fault", "RESET of the faulted queue", "the other process after the fault", "REMOVE_QUEUE", "done"};
            const auto& u = r.user;
            const uint32_t at = static_cast<uint32_t>(u.step);
            const bool ok = u.step == UserStep::Done;
            {
              Entry uq(ok ? Level::Ok : Level::Warning, "GPU");
              uq.text(ok ? "user queues: two processes' compute queues ran through the MES in " : "user queues: failed at ").text(ok ? "" : at < 14 ? kUserSteps[at] : "?");
              if (!ok) uq.text(" after ");
              uq.dec(u.microseconds).text(" us; ring tests ").dec(u.ring_us[0]).text("/").dec(u.ring_us[1]).text(" us (").hex(u.ring_value[0]).text("/");
              uq.hex(u.ring_value[1]).text("), both dispatching at once ").dec(u.dispatch_us).text(" us (").dec(u.mismatches[0]).text("/").dec(u.mismatches[1]);
              uq.text(" wrong), TLB flush and remap ").dec(u.tlb_us).text(" us (").dec(u.tlb_mismatches).text(" wrong, ").dec(u.old_page_changed).text(" in the old page)");
            }
            {
              Entry uf(ok ? Level::Info : Level::Warning, "GPU");
              uf.text("user queues: fault record: status ").hex(u.fault_status).text(" VMID ").dec(u.fault_vmid).text(" page ").hex(u.fault_addr_hi);
              uf.text(":").hex(u.fault_addr_lo).text(", fence ").dec(u.fault_fence).text(" in ").dec(u.fault_us).text(" us; tables ").dec(u.tables[0]).text("/").dec(u.tables[1]);
              uf.text("; last MES status ").dec(u.mes.api_status).text(", TLB flush of VMIDs ").hex(u.flushed_vmids).text(" in ").dec(u.flush_us).text(" us; GRBM_STATUS ").hex(u.grbm_status);
              uf.text(", CP_STAT ").hex(u.cp_stat);
            }
            {
              Entry ur(ok ? Level::Info : Level::Warning, "GPU");
              ur.text("user queues: the faulting queue ").text(u.fault_fenced ? "reached its fence" : "stopped").text(u.reset ? ", reset in " : ", not reset");
              if (u.reset) ur.dec(u.reset_us).text(" us");
              ur.text(", removed in ").dec(u.remove_us[0]).text(" us; the other process after it ").dec(u.after_us).text(" us (").dec(u.after_mismatches);
              ur.text(" wrong), removed in ").dec(u.remove_us[1]).text(" us");
            }
            if (!ok) {
              {
                Entry ud(Level::Info, "GPU");
                ud.text("user queues: MQD active ").hex(u.mqd_active).text(" VMID ").hex(u.mqd_vmid).text(" rptr ").hex(u.mqd_rptr).text(" doorbell ").hex(u.mqd_doorbell);
                ud.text("; written back rptr ").hex(u.rptr_written[0]).text("/").hex(u.rptr_written[1]).text(", wptr ").hex(u.wptr_written[0]).text("/").hex(u.wptr_written[1]);
                ud.text("; VMID 8-15 tables");
                for (uint64_t base : u.vmid_table) ud.text(" ").hex(base);
              }
              for (uint32_t i = 0; i < u.hqds; ++i) {
                const auto& h = u.hqd[i];
                Entry uh(Level::Info, "GPU");
                uh.text("user queues: HQD pipe ").dec(h.pipe).text(" queue ").dec(h.queue).text(" VMID ").dec(h.vmid).text(" doorbell ").hex(h.doorbell);
                uh.text(" control ").hex(h.control).text(" rptr ").hex(h.rptr).text(" wptr ").hex(h.wptr).text(" base ").hex(h.base_lo).text(" MQD ").hex(h.mqd_lo);
              }
            }
          }
          // A triangle through the NGG pipeline on the gfx ring.
          if (r.draw_tried) {
            using DrawStep = hardware::AmdGfx11Rings::DrawStep;
            static constexpr const char* kDrawSteps[] = {"not started", "memory", "the fence", "the pixels", "done"};
            const auto& d = r.draw;
            const uint32_t at = static_cast<uint32_t>(d.step);
            const bool ok = d.step == DrawStep::Done;
            Entry dr(ok ? Level::Ok : Level::Warning, "GPU");
            dr.text(ok ? "draw: a triangle through the NGG pipeline in " : "draw: failed at ").text(ok ? "" : at < 5 ? kDrawSteps[at] : "?");
            if (!ok) dr.text(" after ");
            dr.dec(d.microseconds).text(" us; ").dec(d.drawn).text(" pixels drawn, ").dec(d.inside).text(" inside, ").dec(d.wrong).text(" wrong");
            if (d.wrong != 0) dr.text(" (first ").dec(d.first_wrong).text(" = ").hex(d.first_wrong_value).text(")");
            dr.text("; centre ").hex(d.center).text(", fence ").hex(d.fence).text(", ").dec(d.packets_dwords).text(" dwords; GRBM_STATUS ").hex(d.grbm_status);
            dr.text(", CP_STAT ").hex(d.cp_stat);
          }
          if (r.draw_tried) {
            const auto& d = r.draw;
            Entry ds(d.step == hardware::AmdGfx11Rings::DrawStep::Done ? Level::Info : Level::Warning, "GPU");
            ds.text("draw: pixel shader flag ").hex(d.ps_flag).text("; statistics PS ").dec(d.stats[0]).text(" clipper ").dec(d.stats[2]).text("/").dec(d.stats[1]);
            ds.text(" VS ").dec(d.stats[3]).text(" GS ").dec(d.stats[4]).text("/").dec(d.stats[5]).text(" assembled ").dec(d.stats[6]).text("/").dec(d.stats[7]);
          }
          if (r.draw_tried) {
            const auto& d = r.draw;
            Entry dv(Level::Info, "GPU");
            dv.text("draw: vertex lanes (v5 v0 s2 s3)");
            for (const auto& lane : d.vs_lanes) dv.text(" ").hex(lane[0]).text(" ").hex(lane[1]).text(" ").hex(lane[2]).text(" ").hex(lane[3]).text(";");
          }
          if (r.step >= Step::GfxTest) cp(r.gfx);
          ring("SDMA 0 ring", r.sdma, r.sdma_tested, r.sdma_tested && r.sdma.value == hardware::AmdGfx11Rings::kTestValue);
          Entry db(Level::Info, "GPU");
          db.text(r.doorbells ? "doorbell page mapped; NBIO doorbell aperture " : "no doorbell page; NBIO doorbell aperture ").hex(r.nbio_doorbell_before).text(" -> ").hex(r.nbio_doorbell_after);
        }
      }
      // 3D on the engine: its own render node, held to the same self-tests as the other back ends, then a Direct3D adapter if it draws the
      // Direct3D triangle. Like the Vega M's, each draw is a round trip to the GPU, so the desktop's own renderer does not use it.
      if (hardware::AmdGfx11Rings* rings = video_codecs.amd_gfx11_draw_rings()) {
        gfx11_node = UniquePointer<graphics::RenderNode>::make(shared_allocator, nullptr, nullptr, nullptr, shared_allocator, true, nullptr, false, nullptr, rings);
        if (gfx11_node && gfx11_node->accelerated()) {
          graphics::DxgFallback gfx11_why;
          bool gfx11_fell_back = false;
          const uint32_t reference = dxg_adapters - 1;   // (the CPU renderer's adapter, the last one so far)
          if (graphics::register_dxg_node(dxg_kernel, *gfx11_node, shared_allocator, false, &gfx11_fell_back, &gfx11_why, ram.total_bytes() / 2)) {
            uint32_t index = dxg_adapters++;
            while (dxg_kernel.adapter(index + 1)) ++index;   // (the one just added: the last; dxg_adapters counts the same ones)
            Entry(Level::Ok, "GPU").text("3D: the graphics engine is a Direct3D adapter (the CPU renderer draws what the engine cannot; each engine draw is a round trip)");
            uint32_t wrong = kNotRun;
            const uint64_t engine_before = gfx11_node->gfx11_engine_draws();
            kernel::run_on_large_stack([&] { wrong = dxg_conformance(index, reference); });
            Entry(Level::Info, "GPU").text("3D: the engine drew ").dec(gfx11_node->gfx11_engine_draws() - engine_before).text(" of the conformance draws, the CPU the rest");
            graphics::RenderNode::Gfx11InPlaceCheck in_place;
            kernel::run_on_large_stack([&] { in_place = gfx11_node->check_gfx11_in_place(); });
            if (in_place.ran) {
              const bool all = in_place.bgra_ok && in_place.rgba_ok && in_place.texture_ok && in_place.copied_ok && in_place.targets_in_place && in_place.textures_in_place;
              Entry(all ? Level::Ok : Level::Warning, "GPU")
                  .text("3D: images in video memory: B8G8R8A8 ").text(in_place.bgra_ok ? "right" : "WRONG").text(", R8G8B8A8 ").text(in_place.rgba_ok ? "right" : "WRONG")
                  .text(", texture ").text(in_place.texture_ok ? "right" : "WRONG").text(" (").dec(in_place.texture_wrong).text(" texels wrong), copied target ")
                  .text(in_place.copied_ok ? "right" : "WRONG").text("; in place ").dec(in_place.targets_in_place).text(" targets, ").dec(in_place.textures_in_place)
                  .text(" textures, copied ").dec(in_place.targets_copied).text(" targets, ").dec(in_place.textures_copied).text(" textures");
              Entry seen(Level::Info, "GPU");
              seen.text("3D: colour targets read back (want ff ff 80 40):");
              for (uint32_t k = 0; k < 4; ++k) seen.text(in_place.drew[k] ? " [" : " [not drawn ").hex(in_place.seen[k][0]).text(" ").hex(in_place.seen[k][1]).text(" ").hex(in_place.seen[k][2]).text("]");
              for (uint32_t k = 0; k < graphics::RenderNode::Gfx11InPlaceCheck::kMapCases; ++k) {
                Entry map(Level::Info, "GPU");
                map.text("3D: coverage ").dec(k).text(in_place.mapped[k] ? ":" : ": not drawn");
                for (uint32_t y = 0; y < 8 && in_place.mapped[k]; ++y) {
                  char row[18] = {' '};
                  for (uint32_t x = 0; x < 16; ++x) row[1 + x] = (in_place.maps[k][y] >> x & 1) ? '#' : '.';
                  row[17] = 0;
                  map.text(row);
                }
              }
              Entry(Level::Info, "GPU")
                  .text("3D: a draw into 1920 x 1080: ").dec(in_place.in_place_us).text(" us in video memory, ").dec(in_place.copied_us)
                  .text(" us copied (1900 x 1080: in ").dec(in_place.copy_in_us).text(" us, engine ").dec(in_place.engine_us).text(" us, out ").dec(in_place.copy_out_us).text(" us)");
            }
            // The engine becomes the default adapter (the first one listed: what a program gets when it names none) when it drew every scene it
            // takes as the CPU renderer does, and the screen goes with it while the first adapter is the CPU renderer on the firmware's
            // framebuffer, which is this APU's display engine showing it. Not when the first one is another GPU's driver: that one drives
            // its own outputs.
            dxgk::Adapter* first = dxg_kernel.adapter(0);
            const bool screen = first && first->display() && !first->caps().accelerated;
            if (wrong == 0 && (!screen || gfx11_node->set_gfx11_display(first->display())) && dxg_kernel.make_default_adapter(index, screen)) {
              Entry(Level::Ok, "GPU").text("3D: the graphics engine is the default Direct3D adapter").text(screen ? ", and it presents to the screen" : "");
            } else {
              Entry(Level::Warning, "GPU").text("3D: the graphics engine is not the default adapter (").text(wrong == 0 ? "the kernel refused the change" : "a conformance scene was wrong").text(")");
            }
          } else {
            Entry(Level::Warning, "GPU").text("3D: the graphics engine failed the Direct3D self-test, step ").text(gfx11_why.step).text(gfx11_why.picture_wrong ? " (the picture was wrong)" : "");
            gfx11_node = UniquePointer<graphics::RenderNode>();
          }
        } else {
          Entry(Level::Warning, "GPU").text("3D: not used - ").text(gfx11_node ? gfx11_node->software_reason() : "out of memory");
          gfx11_node = UniquePointer<graphics::RenderNode>();
        }
      }
    }
    // Bring up the video engines that were planned and confirmed (AMD VCN 1.0: Ryzen 2000/3000 APUs). An engine that comes up is tested at once: it decodes a short
    // H.264 stream this OS encodes, and must give the CPU's pictures byte for byte, or it is stopped again and H.264 stays on the CPU; H.265 and AV1 have their own tests and stay on the
    // CPU when they fail. Engines are stopped at shutdown.
    // This is the one switch: set it false to leave every engine unstarted.
    constexpr bool kStartVideoEngines = true;
    if (kStartVideoEngines && clock_ok && paging_ok) {
      for (uint32_t i = 0; i < video_codecs.count(); ++i) {
        hardware::IVideoCodecDevice& engine_device = *video_codecs.at(i);
        if (!engine_device.firmware_status()[0]) continue;   // nothing to start on this device
        const bool started = engine_device.start_hardware(clock);
        const bool decoding = started && engine_device.info().accelerated_decode_codecs != 0;
        Entry video(started ? Level::Ok : Level::Warning, "Video");
        video.text(engine_device.name());
        if (decoding) {
          // Which codecs run on the engine: each passed its own self-test.
          const uint32_t served = engine_device.info().accelerated_decode_codecs;
          video.text(": engine started, decode runs on it for");
          const struct { hardware::VideoCodec codec; const char* name; } codecs[] = {{hardware::VideoCodec::H264, " H.264"}, {hardware::VideoCodec::Hevc, " H.265"}, {hardware::VideoCodec::Vp9, " VP9"}, {hardware::VideoCodec::Av1, " AV1"}};
          for (const auto& c : codecs)
            if (served & hardware::codec_mask(c.codec)) video.text(c.name);
          video.text(" (self-tests passed)");
        } else {
          video.text(started ? ": engine started (idle)" : ": engine not started - ").text(started ? "" : engine_device.firmware_status());
        }
      }
    }
    // The system database: one file on the root volume (/AppStore/System/system.db) where the OS and its programs keep their settings; the Database
    // window can open it too (system://localhost/system). Without a writable root volume it lives in memory for this session.
    database::local::LocalDatabase system_database(shared_allocator, &explorer_files.file_system(), filesystem::layout::kSystemDatabase);
    system_database.open();
    // The root certificates for https: the bundle on the system volume (/certs/ca-bundle.pem) or else the one built into the image.
    crypto::TrustStore web_roots(shared_allocator);
    network::TlsConfig web_tls;
    const uint32_t roots = network::load_ca_bundle(web_roots, &explorer_files.file_system(), shared_allocator);
    web_tls.trust = &web_roots;
    web_tls.random = &smb_random;
    web_tls.clock = unix_seconds;
    web_tls.clock_context = st;
    page_loader.set_tls(&web_tls);
    databases.transport().set_tls(&web_tls);
    databases.set_file_system(&explorer_files.file_system());
    Entry(Level::Info, "Web").dec(roots).text(" trusted root certificates");
    // Remote Desktop (RDP and VNC): the same interfaces, random numbers, root certificates and accepted identities as the other clients.
    if (!smb_random.ready()) smb_random.initialize();
    network::remote::SessionEnvironment remote_environment;
    remote_environment.network = &smb_network;
    remote_environment.random = &smb_random;
    remote_environment.roots = &web_roots;
    remote_environment.trust = &host_trust;
    remote_environment.unix_seconds = unix_seconds;
    remote_environment.clock_context = st;
    // RDP's channels: the sound plays through the mixer, the microphone records through the capture hub, the shared folder is in the
    // system's files, the printers are the system's.
    struct RemotePrinters final : network::remote::IRedirectedPrinters {
      explicit RemotePrinters(hardware::SystemPrinters& printers) : printers(printers) {}
      uint32_t printer_count() override { return printers.count(); }
      SharedPointer<hardware::IPrinter> printer(uint32_t index) override { return printers.share(index); }
      hardware::SystemPrinters& printers;
    } remote_printers(printers);
    // The serial and parallel ports, offered as COMn and LPTn when the window's "Share Serial Ports" is on.
    struct RemotePorts final : network::remote::IRedirectedPorts {
      RemotePorts(hardware::SystemSerialPorts& serial, hardware::SystemParallelPorts& parallel) : serial(serial), parallel(parallel) {}
      uint32_t serial_port_count() override { return serial.count(); }
      SharedPointer<hardware::ISerialPort> serial_port(uint32_t index) override { return serial.share(index); }
      uint32_t parallel_port_count() override { return parallel.count(); }
      SharedPointer<hardware::IParallelPort> parallel_port(uint32_t index) override { return parallel.share(index); }
      hardware::SystemSerialPorts& serial;
      hardware::SystemParallelPorts& parallel;
    } remote_ports(serial_ports, parallel_ports);
    remote_environment.ports = &remote_ports;
    remote_environment.mixer = mixer.get();
    remote_environment.capture = capture_hub.get();
    remote_environment.files = &explorer_files.file_system();
    remote_environment.printers = &remote_printers;
    // Easy Print: redirected printers take XPS documents from the server's programs, rendered here for the printer (src/Document/Xps).
    document::xps::EasyPrintDriver easy_print(shared_allocator);
    remote_environment.easy_print = &easy_print;
    remote_environment.smart_cards = smartcard::system_smart_cards();
    desktop.set_remote_environment(&remote_environment);

    database::local::LocalDriver system_driver(shared_allocator);
    system_driver.add_database("system", &system_database);
    databases.manager().add_driver(&system_driver);
    database::local::SystemSettings settings(shared_allocator, system_database);
    const int64_t boots = settings.get_int("system", "boot_count", 0) + 1;
    settings.set_int("system", "boot_count", boots);
    desktop.set_settings(&settings, "system://localhost/system");
    if (system_database.persistent()) Entry(Level::Ok, "Database").text("system database ").text(system_database.path()).text(", boot ").dec(static_cast<uint64_t>(boots));
    else Entry(Level::Warning, "Database").text("system database is in memory only: ").text(system_database.problem().view());
    // The registry of Windows programs outlasts a restart (C:\Windows\System32\config\Registry.tcos): read back before any Windows program runs, written
    // again by the "registry" thread a couple of seconds after something changed, and a last time at shutdown.
    switch (process::windowsabi::registry_attach_storage(shared_allocator, explorer_files.file_system(), unix_seconds(st))) {
      case process::windowsabi::RegistryLoad::Loaded: Entry(Level::Ok, "Registry").text("read back from ").text(filesystem::layout::kWindowsRegistryFile); break;
      case process::windowsabi::RegistryLoad::NoFile: Entry(Level::Info, "Registry").text("nothing saved yet: starts with the built-in keys"); break;
      case process::windowsabi::RegistryLoad::Damaged: Entry(Level::Warning, "Registry").text("the saved registry was damaged (kept as ").text(filesystem::layout::kWindowsRegistryBadFile).text("): starts with the built-in keys"); break;
      case process::windowsabi::RegistryLoad::NotMerged: Entry(Level::Warning, "Registry").text("out of memory reading ").text(filesystem::layout::kWindowsRegistryFile).text(": changes are not saved this session"); break;
    }
    struct RegistryWriter {
      bool stop = false;
      kernel::Thread* thread = nullptr;
      static void main(void* self) {
        RegistryWriter* w = static_cast<RegistryWriter*>(self);
        bool failing = false;
        for (uint32_t tick = 1; !__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE); ++tick) {
          kernel::sleep_us(250000);
          if (tick % 8 != 0) continue;      // (every 2 s: a setup program's burst of writes is saved once, not key by key)
          const bool saved = process::windowsabi::registry_save(true);
          if (!saved && !failing) Entry(Level::Warning, "Registry").text("could not write ").text(filesystem::layout::kWindowsRegistryFile).text(": changes are in memory only for now");
          failing = !saved;
        }
      }
    } registry_writer;
    if (kernel::running()) registry_writer.thread = kernel::spawn(&RegistryWriter::main, &registry_writer, "registry");
    if (stacks.count() > 0) {
      SharedPointer<network::NfsVolume> nfs_volume = SharedPointer<network::NfsVolume>::make(shared_allocator, nfs);
      if (nfs_volume && explorer_files.mounts().mount(desktop::FileExplorer::kNfsFolder, SharedPointer<filesystem::IVolume>(nfs_volume), 0xFFFFFFFFu))
        desktop.explorer().set_nfs_login_handler(on_nfs_login, &nfs_login);
    }
    if (stacks.count() > 0 && smb_random.initialize()) {
      SharedPointer<network::SmbVolume> smb_volume = SharedPointer<network::SmbVolume>::make(shared_allocator, smb);
      if (smb_volume && explorer_files.mounts().mount(desktop::FileExplorer::kNetworkFolder, SharedPointer<filesystem::IVolume>(smb_volume), 0xFFFFFFFFu))
        desktop.explorer().set_login_handler(on_smb_login, &smb_login);
      SharedPointer<network::NetworkVolume<network::SftpFileSystem>> sftp_volume = SharedPointer<network::NetworkVolume<network::SftpFileSystem>>::make(shared_allocator, sftp);
      if (sftp_volume && explorer_files.mounts().mount(desktop::FileExplorer::kSftpFolder, SharedPointer<filesystem::IVolume>(sftp_volume), 0xFFFFFFFFu))
        desktop.explorer().set_sftp_login_handler(on_password_login<network::SftpFileSystem>, &sftp_login);
      SharedPointer<network::NetworkVolume<network::FtpFileSystem>> ftps_volume = SharedPointer<network::NetworkVolume<network::FtpFileSystem>>::make(shared_allocator, ftps);
      if (ftps_volume && explorer_files.mounts().mount(desktop::FileExplorer::kFtpsFolder, SharedPointer<filesystem::IVolume>(ftps_volume), 0xFFFFFFFFu))
        desktop.explorer().set_ftps_login_handler(on_password_login<network::FtpFileSystem>, &ftps_login);
    }
    SystemPrintService print_service(shared_allocator, printers);
    desktop.set_print_service(&print_service);
    desktop.set_monitors(&monitors);
    desktop.set_graphics(&dxg_kernel, &system_graphics, opengl::system_gl());
    // (a Linux process's nice value and scheduling policy stand for the class of its GPU work: docs/GpuScheduling.md)
    process::linuxabi::set_gpu_class_hook([](uint64_t pid, uint8_t priority_class) {
      if (dxgk::Kernel* k = dxgk::system_kernel()) (void)k->set_process_priority_class(pid, static_cast<gpusched::PriorityClass>(priority_class));
    });
    desktop.set_gpu_foreground_hook([](void* kernel, uint64_t process) { static_cast<dxgk::Kernel*>(kernel)->set_foreground_process(process); }, &dxg_kernel);
    // The Direct3D layer's queued work - command streams, presents, fence operations - runs on a thread of its own (dxgk::Kernel::set_work_signal), so that a
    // program's thread goes on with its next frame while the last one is replayed to the device: running the streams in the program's own calls was most of a
    // game's frame. (The boot's conformance scenes above ran without it.) On the way out the signal goes first, which runs what is left on this thread.
    struct DxgWorker final : dxgk::IWorkSignal {
      dxgk::Kernel& k;
      kernel::Event queued{true};
      bool stop = false;
      kernel::Thread* thread = nullptr;
      explicit DxgWorker(dxgk::Kernel& kernel) : k(kernel) {}
      void work_queued() override { queued.set(); }      // (from inside the kernel's lock: only a wake-up)
      static void main(void* self) {
        DxgWorker* w = static_cast<DxgWorker*>(self);
        // (at the Direct3D kernel's lock the worker is a client like the programs whose calls wait there, of four times a program's weight: what it runs
        // while it holds the lock is every program's work - SchedulerLock.hpp)
        gpusched::set_thread_class(gpusched::PriorityClass::High);
        for (;;) {
          w->queued.wait();
          if (__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) return;
          // (a submission at a time: the program's calls get the kernel's lock in between. `held`: work is left for now - Idle work waiting for the other
          // processes to stay quiet, or a full queue of a GPU that schedules by itself - and nothing will signal when its time has come: look again shortly.)
          for (bool held = false; w->k.pump_one(&held) || held;)
            if (held) kernel::sleep_us(100);
        }
      }
      ~DxgWorker() {
        k.set_work_signal(nullptr);
        __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
        queued.set();
        if (thread) kernel::join(thread);
      }
    } dxg_worker(dxg_kernel);
    if (kernel::running()) {
      dxg_worker.thread = kernel::spawn(&DxgWorker::main, &dxg_worker, "dxg-worker");
      if (dxg_worker.thread) dxg_kernel.set_work_signal(&dxg_worker);
    }
    VBoxDisplayContext vbox_display{&monitors, &desktop};
    guest.set_display_request_handler(on_vbox_display_request, &vbox_display);
    desktop.set_display_changer(&DisplayPipeline::apply, &display_pipeline);
    // The monitors as they were left: resolutions, rates, scales, rotations, places and the primary (Display Settings' choices, kept in the settings).
#ifdef TCOS_DISPLAY_ROTATION
    constexpr bool kUseSavedLayout = false;      // (the forced rotation wins, and is saved: the next build without it starts turned)
#else
    constexpr bool kUseSavedLayout = true;
#endif
    switch (desktop.restore_monitor_layout(kUseSavedLayout).status) {
      case hardware::LayoutRestore::Status::Restored:
        Entry(Level::Ok, "Monitors").text("restored the saved layout: desktop ").dec(monitors.desktop_width()).text("x").dec(monitors.desktop_height()); break;
      case hardware::LayoutRestore::Status::Partial:
        Entry(Level::Info, "Monitors").text("restored the saved settings of the monitors that were known; the others are in the default row"); break;
      case hardware::LayoutRestore::Status::Damaged:
        Entry(Level::Warning, "Monitors").text("the saved layout was damaged: the default layout is used"); break;
      case hardware::LayoutRestore::Status::NoMatch: break;
    }
    desktop.set_hardware_inventory(&inventory);
    desktop.set_device_details(&inventory);
    desktop.set_network_details(&network_details);
    desktop.set_wireless_details(&wireless_details);
#ifdef TCOS_BLUETOOTH
    if (bluetooth_details) desktop.set_bluetooth_details(bluetooth_details.get());
#endif
    desktop.set_media_services(mixer.get(), &video_codecs, &clock);
    desktop.set_capture_hub(capture_hub.get());
    desktop.set_midi_output(&usb_midi);
    desktop.set_clipboard(&clipboard);
    process::win32k::user_misc::install_clipboard_bridge(&clipboard);      // the desktop's clipboard and the Windows programs' clipboard are one
    struct ClipboardBridgeGuard { ~ClipboardBridgeGuard() { process::win32k::user_misc::install_clipboard_bridge(nullptr); } } clipboard_bridge_guard;      // (gone before the clipboard is)
    // The Windows programs' windows and input: each of their windows is one of the desktop's, which hands them the keyboard and the mouse (Win32kDesktopBridge.hpp).
    // (The desktop attaches the bridge at its first pump, once it knows its size.)
    process::win32k::DesktopBridge windows_bridge;
    desktop.set_windows_session(&windows_bridge);
    struct WindowsBridgeGuard { desktop::Desktop& d; ~WindowsBridgeGuard() { d.set_windows_session(nullptr); } } windows_bridge_guard{desktop};      // (the desktop lets go first)
    // The X programs' windows: the kernel's X server (src/X11), the desktop its window manager, so an X window gets the same frame as a Windows one. Linux
    // and Windows programs reach it at DISPLAY=:0 over the system's AF_UNIX sockets (the abstract name /tmp/.X11-unix/X0, and that path in the Linux tree).
    x11::Server x11_server(shared_allocator, [] { return hardware::uptime_us() / 1000; });
    desktop.set_x11_session(&x11_server);
    struct X11Guard { desktop::Desktop& d; ~X11Guard() { d.set_x11_session(nullptr); } } x11_guard{desktop};      // (the desktop lets go first)
    UniquePointer<x11::SocketServer> x11_sockets;
    if (desktop::ensure_system_objects(shared_allocator)) {      // (the sockets live with the system's objects, made here if no program made them yet)
      if (process::UnixSocketManager* sockets = process::system_unix_sockets()) {
        x11_sockets = UniquePointer<x11::SocketServer>::make(shared_allocator, x11_server, *sockets, shared_allocator);
        if (x11_sockets && x11_sockets->listen(0, &explorer_files.file_system()) && x11_sockets->start()) console::puts("x11: listening on DISPLAY=:0\n");
        else console::puts("x11: the X server could not listen\n");
      }
    }
    // The Wayland programs' windows: the kernel's compositor (src/Wayland), the desktop its window manager again, so a Wayland window gets the same frame
    // as a Windows or an X one. Linux programs reach it at $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY (/run/user/0/wayland-0 in the Linux tree).
    wayland::Server wayland_server(shared_allocator, [] { return hardware::uptime_us() / 1000; });
    desktop.set_wayland_session(&wayland_server);
    wayland_server.set_clipboard_images(&wayland::clipboard_to_png, &wayland::png_to_clipboard);      // (pictures as image/png)
    wayland_server.set_clipboard(&clipboard);      // (copy and paste between Wayland programs and the desktop's)
    struct WaylandGuard { desktop::Desktop& d; ~WaylandGuard() { d.set_wayland_session(nullptr); } } wayland_guard{desktop};      // (the desktop lets go first)
    UniquePointer<wayland::SocketServer> wayland_sockets;
    if (process::UnixSocketManager* sockets = process::system_unix_sockets()) {
      wayland_sockets = UniquePointer<wayland::SocketServer>::make(shared_allocator, wayland_server, *sockets, shared_allocator);
      // GPU buffers (zwp_linux_dmabuf_v1, wp_linux_drm_syncobj_v1): the dmabufs and fences of /dev/dxg; the desktop draws the images in place on their GPU
      if (wayland_sockets && dxgk::system_kernel()) wayland_sockets->set_gpu_images(&wayland::make_dxg_image, &wayland::make_dxg_timeline, dxgk::system_kernel());
      if (wayland_sockets && wayland_sockets->listen(explorer_files.file_system()) && wayland_sockets->start()) console::puts("wayland: listening on wayland-0\n");
      else console::puts("wayland: the compositor could not listen\n");
    }
    // The kernel's PipeWire (src/PipeWire): one media graph over the mixer for every kind of program, so that their sound is mixed. The native programs'
    // streams show up in it by themselves; Linux programs reach it at $XDG_RUNTIME_DIR/pipewire-0 (PipeWire's protocol) and $XDG_RUNTIME_DIR/pulse/native
    // (PulseAudio's, as pipewire-pulse serves it), Windows programs through winmm.dll, dsound.dll, WASAPI and NtTcosAudio. Recording goes the same ways
    // through the capture hub: the graph's source is the microphone it shares. (Gone before the mixer and the hub are.)
    pipewire::Graph media_graph(shared_allocator, mixer.get(), capture_hub.get());
    // Encoded video (H.264, VP9, ...) that a raw watcher takes, or the Video Viewer shows, is decoded by sessions of the machine's video codecs; raw
    // video a watcher takes compressed (Motion JPEG, H.264) is encoded by them.
    struct GraphVideoCodecs final : pipewire::IVideoCodecs {
      hardware::SystemVideoCodecs& codecs;
      explicit GraphVideoCodecs(hardware::SystemVideoCodecs& c) : codecs(c) {}
      bool can_decode(hardware::VideoCodec codec) const override { return (codecs.decode_codecs() & hardware::codec_mask(codec)) != 0; }
      UniquePointer<hardware::IVideoDecoder> create_decoder(const hardware::DecoderConfig& config) override { return codecs.create_decoder(config); }
      bool can_encode(hardware::VideoCodec codec) const override { return (codecs.encode_codecs() & hardware::codec_mask(codec)) != 0; }
      UniquePointer<hardware::IVideoEncoder> create_encoder(const hardware::EncoderConfig& config) override { return codecs.create_encoder(config); }
    } graph_video_codecs(video_codecs);
    media_graph.set_video_codecs(&graph_video_codecs);
    pipewire::NativeServer pipewire_native(media_graph, shared_allocator, [] { return hardware::uptime_us() * 1000; });
    // MIDI: what programs play sounds on the machine's synthesizer (a USB one, the MPU-401, else the software one); what keyboards play is heard by
    // the programs that record MIDI. (Undone before the graph goes.)
    media_graph.midi_bus().set_output(&usb_midi.program_output());
    usb_midi.set_input_tap(&media_graph.midi_bus());
    struct MidiGuard {
      hardware::UsbMidiService& s;
      pipewire::Graph& g;
      ~MidiGuard() {
        s.set_input_tap(nullptr);
        g.midi_bus().set_output(nullptr);
      }
    } midi_guard{usb_midi, media_graph};
    // The remembered stream volumes (module-stream-restore, loaded as PulseAudio's default.pa does; a file in the PipeWire folder of the AppStore).
    pipewire::FileStreamRestore stream_restore_file(explorer_files.file_system());
    pipewire::PulseServer pipewire_pulse(media_graph, shared_allocator);
    pipewire_pulse.set_stream_restore_storage(&stream_restore_file);
    pipewire::StackRtpNetwork rtp_network;      // (module-rtp-send and -recv over the system's network stacks)
    pipewire_pulse.set_rtp_network(&rtp_network);
    pipewire::KernelPipeFiles pipe_files(shared_allocator, explorer_files.file_system());      // (module-pipe-sink and -source: Linux FIFOs)
    pipewire_pulse.set_pipe_files(&pipe_files);
    {
      uint32_t restore_error = 0;
      if (!pipewire_pulse.load_module(StringView("module-stream-restore"), StringView(), &restore_error))
        Entry(Level::Warning, "PipeWire").text("module-stream-restore did not load: ").dec(restore_error);
    }
    pipewire::WindowsAudioService windows_audio(media_graph, shared_allocator);
    // The cameras as video sources of the graph (a node each; a camera streams while a program watches it): updated from the loop below.
    pipewire::CameraSources camera_sources(media_graph, shared_allocator);
    uint64_t camera_sources_us = 0;
    // The screen as a video source too (screen sharing): the desktop's window hands it a copy of what it draws while a program watches.
    pipewire::ScreenSource screen_source(media_graph, shared_allocator);
    struct ScreenTap final : gui::IFrameTap {
      pipewire::ScreenSource& s;
      explicit ScreenTap(pipewire::ScreenSource& source) : s(source) {}
      ArrayView<uint32_t> frame_wanted(uint32_t width, uint32_t height) override { return s.frame_wanted(width, height, hardware::uptime_us()); }
      void frame_read(uint32_t width, uint32_t height) override { s.frame_read(width, height, static_cast<int64_t>(hardware::uptime_us() * 1000)); }
    } screen_tap(screen_source);
    struct ScreenTapGuard {
      gui::Window& w;
      ~ScreenTapGuard() { w.set_frame_tap(nullptr); }      // (before the source goes)
    } screen_tap_guard{desktop.window()};
    // ... and what programs present straight to the display (the Direct3D kernel's presents: the 3D test, a full-screen Direct3D program), which the
    // desktop's frames do not hold.
    struct PresentTap final : dxgk::IPresentTap {
      pipewire::ScreenSource& s;
      explicit PresentTap(pipewire::ScreenSource& source) : s(source) {}
      ArrayView<uint32_t> present_wanted(uint32_t width, uint32_t height) override {
        return s.frame_wanted(width, height, hardware::uptime_us(), pipewire::ScreenOrigin::Program);
      }
      void present_read(uint32_t width, uint32_t height) override { s.frame_read(width, height, static_cast<int64_t>(hardware::uptime_us() * 1000)); }
    } present_tap(screen_source);
    struct PresentTapGuard {
      dxgk::Kernel& k;
      ~PresentTapGuard() { k.set_present_tap(nullptr); }      // (before the source goes)
    } present_tap_guard{dxg_kernel};
    if (screen_source.start()) {
      desktop.window().set_frame_tap(&screen_tap);
      dxg_kernel.set_present_tap(&present_tap);
    }
    // The desktop's Video Viewer watches the graph's video producers through the kernel's own watcher.
    pipewire::VideoWatcher video_watcher(media_graph, shared_allocator);
    struct ViewerSources final : desktop::IVideoSources {
      pipewire::VideoWatcher& w;
      allocators::IAllocator& a;
      List<uint32_t> ids;
      ViewerSources(pipewire::VideoWatcher& watcher, allocators::IAllocator& alloc) : w(watcher), a(alloc), ids(alloc) {}
      uint32_t source_count() override {
        w.producers(&ids);
        return static_cast<uint32_t>(ids.count());
      }
      bool source(uint32_t index, uint32_t* id, String* name) override {
        if (index >= ids.count()) return false;
        *id = ids[index];
        return w.name_of(ids[index], name);
      }
      bool watch(uint32_t id) override { return w.watch(id); }
      bool latest(uint64_t* sequence, List<uint32_t>* pixels, uint32_t* width, uint32_t* height, StringView* why) override {
        return w.latest(sequence, pixels, width, height, why);
      }
    } viewer_sources(video_watcher, shared_allocator);
    struct ViewerGuard {
      desktop::Desktop& d;
      ~ViewerGuard() { d.set_video_sources(nullptr); }      // (before the watcher goes)
    } viewer_guard{desktop};
    desktop.set_video_sources(&viewer_sources);
    // The GPU images the PipeWire server hands watchers that take DMA-BUFs only (exports of the Direct3D layer's first adapter). Declared before the
    // transport, which holds descriptors of them until it goes.
    pipewire::DxgGpuImages pipewire_gpu_images(dxg_kernel, shared_allocator);
    UniquePointer<pipewire::SocketServer> pipewire_sockets;
    if (media_graph.initialize()) {
      pipewire::install_windows_audio(windows_audio);
      process::win32k::register_process_exit_hook([](uint64_t pid) { pipewire::windows_audio_process_exited(pid); });
      if (process::UnixSocketManager* sockets = process::system_unix_sockets())
        pipewire_sockets = UniquePointer<pipewire::SocketServer>::make(shared_allocator, *sockets, shared_allocator);
      if (pipewire_sockets && dxg_kernel.adapter_count() > 0) pipewire_sockets->set_gpu_images(&pipewire_gpu_images);
      if (pipewire_sockets && pipewire::listen_standard_sockets(*pipewire_sockets, pipewire_native, pipewire_pulse, &explorer_files.file_system(), shared_allocator) &&
          pipewire_sockets->start())
        Entry(Level::Ok, "PipeWire").text("graph running; listening at ").text(filesystem::layout::kLinuxRuntimeFolder).text("/pipewire-0 and /pulse/native");
      else
        Entry(Level::Warning, "PipeWire").text("the PipeWire sockets could not listen");
    }
    // The kernel's D-Bus (src/DBus): the message bus dbus-daemon would be, for the system (/run/dbus/system_bus_socket) and the session
    // ($XDG_RUNTIME_DIR/bus), over the system's AF_UNIX sockets. The kernel serves org.freedesktop.Notifications on the session bus itself: a Notify
    // (notify-send, libnotify) is one of the desktop's toasts. (Gone before the desktop is.)
    struct DesktopNotificationDisplay final : dbus::INotificationDisplay {
      desktop::Desktop& d;
      explicit DesktopNotificationDisplay(desktop::Desktop& desk) : d(desk) {}
      uint32_t show(StringView app, StringView summary, StringView body, uint32_t timeout_ms) override {
        return d.toasts().post(summary.empty() ? app : summary, body, gui::NoticeKind::Information, timeout_ms);
      }
      void close(uint32_t toast) override { d.toasts().dismiss(toast); }
    } dbus_display(desktop);
    char machine_id[33] = {}, system_guid[33] = {}, session_guid[33] = {};
    const bool dbus_ids = dbus::load_machine_id(&explorer_files.file_system(), smb_entropy, ArrayView<char>(machine_id, 33)) &&
                          dbus::random_hex_id(smb_entropy, ArrayView<char>(system_guid, 33)) && dbus::random_hex_id(smb_entropy, ArrayView<char>(session_guid, 33));
    dbus::ProgramActivator dbus_activator(explorer_files.file_system(), shared_allocator);      // (before the buses: it outlives their use of it)
    dbus::Bus system_bus(shared_allocator, dbus::BusKind::System, StringView(system_guid), StringView(machine_id));
    dbus::Bus session_bus(shared_allocator, dbus::BusKind::Session, StringView(session_guid), StringView(machine_id));
    dbus::NotificationService dbus_notifications(session_bus, dbus_display, shared_allocator);
    // Services started on demand: the programs the .service files in the standard folders name (a message for such a name, or StartServiceByName).
    {
      namespace layout = filesystem::layout;
      const StringView session_folders[] = {layout::kSessionServicesFolder, layout::kLocalSessionServicesFolder};
      const StringView system_folders[] = {layout::kSystemServicesFolder, layout::kLocalSystemServicesFolder};
      const StringView session_units[] = {layout::kLocalUserUnitsFolder, layout::kUserUnitsFolder};
      const StringView system_units[] = {layout::kLocalSystemUnitsFolder, layout::kSystemUnitsFolder};
      session_bus.set_activation(&dbus_activator, &explorer_files.file_system(), ArrayView<const StringView>(session_folders, 2), ArrayView<const StringView>(session_units, 2));
      system_bus.set_activation(&dbus_activator, &explorer_files.file_system(), ArrayView<const StringView>(system_folders, 2), ArrayView<const StringView>(system_units, 2));
    }
    UniquePointer<dbus::SocketServer> dbus_sockets;
    if (dbus_ids && dbus_notifications.start()) {
      if (process::UnixSocketManager* sockets = process::system_unix_sockets())
        dbus_sockets = UniquePointer<dbus::SocketServer>::make(shared_allocator, *sockets, shared_allocator);
      if (dbus_sockets && dbus::listen_standard_sockets(*dbus_sockets, system_bus, session_bus, &explorer_files.file_system(), shared_allocator) && dbus_sockets->start())
        Entry(Level::Ok, "D-Bus").text("system and session buses running; listening at ").text(filesystem::layout::kLinuxSystemBusSocket).text(" and ")
            .text(filesystem::layout::kLinuxRuntimeFolder).text("/bus");
      else
        Entry(Level::Warning, "D-Bus").text("the D-Bus sockets could not listen");
    } else {
      Entry(Level::Warning, "D-Bus").text("the buses could not start (no machine id)");
    }
    // The key agent's socket, where Linux programs (ssh, git, ssh-add) find it.
    UniquePointer<network::SshAgentSocketServer> ssh_agent_sockets;
    if (process::UnixSocketManager* sockets = process::system_unix_sockets())
      ssh_agent_sockets = UniquePointer<network::SshAgentSocketServer>::make(shared_allocator, ssh_agent, *sockets, shared_allocator);
    if (ssh_agent_sockets && ssh_agent_sockets->listen_standard_socket(&explorer_files.file_system()) && ssh_agent_sockets->start())
      Entry(Level::Ok, "SSH agent").text("listening at $SSH_AUTH_SOCK");
    else
      Entry(Level::Warning, "SSH agent").text("no socket for Linux programs");
    desktop::appman::HttpNetwork appman_network(shared_allocator, &web_tls);      // the App Manager's downloads (AppImages from AppMan's catalog)
    desktop::appman::KernelSetupHost appman_setup(shared_allocator, explorer_files.file_system());      // runs the setup programs of Windows packages
    desktop.set_appman_setup_host(&appman_setup);
    desktop.set_appman_network(&appman_network);
    SystemAssistant::Parts assistant_parts;      // the Assistant (docs/Assistant.md): models run on this machine's NPU, GPU or CPU
    assistant_parts.cpu = &cpu;
    assistant_parts.npu = &system_npu.npu();   // (not `npu`: the NPU's firmware may have been started since)
    assistant_parts.graphics = &graphics_pool;
    assistant_parts.memory = ram.total_bytes();
    assistant_parts.tls = &web_tls;
    assistant_parts.unix_seconds = wall_clock_seconds;
    SystemAssistant system_assistant(allocator, assistant_parts);
    desktop.set_assistant_host(system_assistant.host());
    maps::HttpMapNetwork maps_network(shared_allocator, &web_tls);      // Maps' downloads (docs/Maps.md)
    maps::MapHost maps_host;
    maps_host.network = &maps_network;
    desktop.set_maps_host(maps_host);
    maps::HttpMapNetwork knowledge_network(shared_allocator, &web_tls, "TheoryCraftOS-KnowledgeBase/1.0");      // the Knowledge Base's downloads (docs/KnowledgeBase.md)
    maps::HttpMapNetwork knowledge_lists(shared_allocator, &web_tls, "TheoryCraftOS-KnowledgeBase/1.0");        // and its lists, during one
    knowledge::KnowledgeHost knowledge_host;
    knowledge_host.network = &knowledge_network;
    knowledge_host.lists = &knowledge_lists;
#ifdef TCOS_KNOWLEDGE_SELFTEST
    // The real drug labels are 1.8 GB: the self test makes its library of a few made-up ones, which come from here instead of from openFDA.
    struct PretendedLabels final : maps::IMapNetwork {
      enum : uint32_t { kFiles = 3, kEach = 400 };
      explicit PretendedLabels(allocators::IAllocator& a) : allocator(a) {}
      allocators::IAllocator& allocator;
      static void print_id(uint32_t n, String* out) {
        for (int shift = 28; shift >= 0; shift -= 4) (void)out->push_back("0123456789abcdef"[(n >> shift) & 15]);
        (void)out->append("-0000-0000-0000-000000000000");
      }
      bool make(uint32_t part, ByteBuffer* zipped) const {
        String t(allocator);
        bool ok = t.append("{\"meta\":{\"last_updated\":\"2026-12-30\",\"results\":{\"skip\":") && t.append_uint(part * kEach) && t.append(",\"limit\":") && t.append_uint(kEach) && t.append(",\"total\":") &&
                  t.append_uint(kFiles * kEach) && t.append("}},\"results\":[");
        for (uint32_t i = 0; i < kEach && ok; ++i) {
          const uint32_t n = part * kEach + i;
          ok = t.append(i ? ",{\"set_id\":\"" : "{\"set_id\":\"");
          print_id(n, &t);
          ok = ok && t.append("\",\"version\":\"1\",\"effective_time\":\"20260101\",\"dosage_and_administration\":[\"Dosage and administration ") &&
               t.append(n % 100 == 7 ? StringView("Give paracetamol every 4 to 6 hours to children, not more than four times in 24 hours.") : StringView("One tablet a day with water.")) &&
               t.append("\"],\"openfda\":{\"brand_name\":[\"") && t.append(n % 100 == 7 ? StringView("Paracetamol for Children ") : StringView("Remedy ")) && t.append_uint(n) &&
               t.append("\"],\"generic_name\":[\"") && t.append(n % 100 == 7 ? StringView("PARACETAMOL") : StringView("REMEDINE")) && t.append("\"],\"manufacturer_name\":[\"A Maker\"]}}");
        }
        media::ZipWriter zip(allocator, zipped);
        return ok && t.append("]}") && zip.add("labels.json", t.view().bytes()) && zip.finish();
      }
      bool fetch(StringView url, uint64_t, String* body, uint32_t* status) override {
        *status = 404, body->clear();
        if (url != knowledge::kLabelListUrl) return false;
        *status = 200;
        bool ok = body->append("{\"results\":{\"drug\":{\"label\":{\"export_date\":\"2026-12-30\",\"partitions\":[");
        for (uint32_t i = 0; i < kFiles; ++i)
          ok = ok && body->append(i ? ",{\"file\":\"https://download.open.fda.gov/" : "{\"file\":\"https://download.open.fda.gov/") && body->append_uint(i) && body->append(".json.zip\",\"size_mb\":\"0.1\"}");
        return ok && body->append("]}}}}");
      }
      bool download(StringView url, uint64_t offset, uint64_t, uint64_t* start, Sink sink, void* context, const bool*) override {
        ByteBuffer zipped(allocator);
        const uint32_t part = static_cast<uint32_t>(url.without_suffix(9).last(1)[0] - '0');
        if (part >= kFiles || !make(part, &zipped) || offset > zipped.size()) return false;
        *start = offset;
        return sink(context, zipped.view().dropped(offset));
      }
      StringView last_error() const override { return "the pretended server does not have it"; }
    };
    static PretendedLabels pretended_labels(shared_allocator);
    if (knowledge::kLabelOffer == TCOS_KNOWLEDGE_SELFTEST) knowledge_host.network = knowledge_host.lists = &pretended_labels;
#endif
    desktop.set_knowledge_host(knowledge_host);
    maps::HttpMapNetwork education_network(shared_allocator, &web_tls, "TheoryCraftOS-Education/1.0");      // Education's downloads (docs/Education.md)
    maps::HttpMapNetwork education_lists(shared_allocator, &web_tls, "TheoryCraftOS-Education/1.0");        // and the list of courses, during one
    education::EducationHost education_host;
    education_host.network = &education_network;
    education_host.lists = &education_lists;
    education_host.today = wall_clock_seconds;
    desktop.set_education_host(education_host);
    desktop.set_file_system(&explorer_files.file_system());
    // "Install TheoryCraftOS" (docs/Installer.md): the wizard's disks, the copy and the firmware's boot entry; Restart Now restarts the machine
    // the way the Start menu's Shut Down ends it (windows with unsaved changes are asked first).
    SystemInstallHost install_host(shared_allocator, storage, explorer_files, smb_entropy, st);
    install_host.set_restart([](void* shell) { static_cast<desktop::Desktop*>(shell)->begin_restart(); }, &desktop);
    desktop.set_install_host(&install_host);
    desktop.set_program_launcher(&program_launcher);
    // The VPN (docs/Vpn.md): its connections and their vault in /AppStore/Vpn, its thread, and the padlock next to the clock. A random
    // generator of its own (the others are not shared between threads); server certificates are checked against the web's roots.
    crypto::DrbgRandom vpn_random(smb_entropy);
    const bool vpn_seeded = vpn_random.initialize(text_as_bytes("TheoryCraftOS VPN"));
    // What an AnyConnect server's host scan is told (docs/Vpn.md; made before the VPN, which uses it until it stops): the files from the file system, the registry of Windows programs and
    // the running programs from the kernel, the adapters from the network stacks - what is there, nothing more.
    struct VpnEndpointHooks {
      static process::windowsabi::RegistryHive hive(network::vpn::EndpointRegistryRoot root) {
        switch (root) {
          case network::vpn::EndpointRegistryRoot::ClassesRoot: return process::windowsabi::RegistryHive::ClassesRoot;
          case network::vpn::EndpointRegistryRoot::CurrentUser: return process::windowsabi::RegistryHive::CurrentUser;
          case network::vpn::EndpointRegistryRoot::LocalMachine: return process::windowsabi::RegistryHive::LocalMachine;
          case network::vpn::EndpointRegistryRoot::Users: return process::windowsabi::RegistryHive::Users;
        }
        return process::windowsabi::RegistryHive::LocalMachine;
      }
      static bool key_exists(void* context, network::vpn::EndpointRegistryRoot root, StringView key) {
        return process::windowsabi::registry_key_exists(*static_cast<allocators::IAllocator*>(context), hive(root), key);
      }
      static bool value(void*, network::vpn::EndpointRegistryRoot root, StringView key, StringView name, uint32_t* type, ByteBuffer* data) {
        return process::windowsabi::registry_get_value(hive(root), key, name, type, data);
      }
      static bool running(void*, StringView name) {
        static kernel::usermode::ProcessInfo programs[256];   // (only the VPN's thread asks)
        const uint32_t n = kernel::usermode::process_snapshot(programs, 256);
        for (uint32_t i = 0; i < n; ++i) {
          const kernel::usermode::ProcessInfo& p = programs[i];
          uint64_t length = 0;
          while (length < sizeof p.name && p.name[length]) ++length;
          const StringView have(p.name, length);
          // (the snapshot keeps the first sizeof name - 1 characters of a longer name)
          if (have.equals_ignore_case(name) || (length == sizeof p.name - 1 && name.size() > length && name.first(length).equals_ignore_case(have))) return true;
        }
        return false;
      }
    };
    network::vpn::EndpointHooks vpn_endpoint_hooks;
    vpn_endpoint_hooks.registry_key_exists = VpnEndpointHooks::key_exists;
    vpn_endpoint_hooks.registry_value = VpnEndpointHooks::value;
    vpn_endpoint_hooks.process_running = VpnEndpointHooks::running;
    vpn_endpoint_hooks.context = &shared_allocator;
    network::vpn::SystemEndpointInfo vpn_endpoint(shared_allocator, &explorer_files.file_system(), &stacks,
                                                  process::default_environment(process::SyscallAbi::Windows), vpn_endpoint_hooks);
    network::vpn::VpnService vpn(shared_allocator, &explorer_files.file_system(), stacks, vpn_random, &web_roots);
    vpn.set_wall_clock(wall_clock_seconds, nullptr);
    vpn.set_endpoint_info(&vpn_endpoint);
    struct VpnDetach {   // (the desktop lets go of the VPN, and of any question its thread waits on, before the VPN stops)
      desktop::Desktop& desktop;
      ~VpnDetach() { desktop.set_vpn(nullptr); }
    } vpn_detach{desktop};
    if (vpn_seeded && vpn.start()) {
      desktop.set_vpn(&vpn);
      Entry(Level::Ok, "VPN").text("ready");
    } else {
      Entry(Level::Warning, "VPN").text(vpn_seeded ? "its thread could not be started" : "no random numbers");
    }
#ifdef TCOS_AUTORUN
    // The program the build names (TCOS_AUTORUN), started on a thread of its own a few seconds after the desktop came up; its output goes to the debug console.
    struct AutoRun {
      allocators::IAllocator* allocator;
      filesystem::IFileSystem* files;
      desktop::Desktop* shell;      // (shut down when an unattended run ends: end_unattended_run)
      static void main(void* argument) {
        AutoRun& a = *static_cast<AutoRun*>(argument);
        kernel::sleep_ms(3000);
        StringView arguments[32];
        uint32_t count = 0;
        StringView rest(TCOS_AUTORUN_ARGUMENTS);
        while (!rest.empty() && count < 32) {      // (the build separates them with 0x1F)
          const uint64_t end = rest.find('\x1f');
          arguments[count++] = end == StringView::npos ? rest : rest.first(end);
          rest = end == StringView::npos ? StringView() : rest.without_prefix(end + 1);
        }
        StringView variables[32];      // (TCOS_AUTORUN_ENVIRONMENT, separated the same way)
        uint32_t variable_count = 0;
        rest = StringView(TCOS_AUTORUN_ENVIRONMENT);
        while (!rest.empty() && variable_count < 32) {
          const uint64_t end = rest.find('\x1f');
          variables[variable_count++] = end == StringView::npos ? rest : rest.first(end);
          rest = end == StringView::npos ? StringView() : rest.without_prefix(end + 1);
        }
        desktop::ProgramRun run;
        run.allocator = a.allocator;
        run.files = a.files;
        run.path = TCOS_AUTORUN;
        run.extra_environment = ArrayView<const StringView>(variables, variable_count);
        const uint64_t slash = run.path.rfind('/');
        run.working_directory = slash == StringView::npos ? StringView("/") : run.path.first(slash);
        run.arguments = ArrayView<const StringView>(arguments, count);
        const StringView name(TCOS_AUTORUN);      // (a Windows program by its .exe; anything else is taken for a Linux one)
        run.kind = name.ends_with(".exe") || name.ends_with(".EXE") ? exe::ExecutableKind::Pe : exe::ExecutableKind::Elf;
        run.output = [](void*, StringView text) { console::puts(text); };
#ifdef TCOS_AUTORUN_ELEVATED
        run.elevated = true;      // (as an administrator, the way the App Manager runs a setup program)
#endif
        console::puts("autorun: starting " TCOS_AUTORUN "\n");
        uint32_t code = 0;
        String message(*a.allocator);
        // Every 20 seconds while it runs, what each of its threads is doing goes to the debug console (kernel::usermode::report).
        static volatile bool running = true;
        kernel::detach(kernel::spawn([](void* context) {
          const allocators::Allocator& heap = *static_cast<const allocators::Allocator*>(context);
          for (uint32_t s = 0; running; ++s) {
            kernel::sleep_ms(1000);
            if (!running || s % 20 != 19) continue;
            kernel::usermode::report();
            console::puts("report: memory free ");      // (the pool below 4 GiB is what DMA allocations can use)
            console::put_dec(int64_t(heap.free_bytes_low() >> 20));
            console::puts(" MiB below 4 GiB, ");
            console::put_dec(int64_t((heap.free_bytes() - heap.free_bytes_low()) >> 20));
            console::puts(" MiB above\n");
          }
        }, static_cast<allocators::Allocator*>(a.allocator), "autorun-report"));      // (the kernel's allocator: see kernel_main)
        const desktop::RunResult result = desktop::run_program(run, &code, &message);
        running = false;
        console::puts("autorun: ended, result ");
        console::put_dec(static_cast<int64_t>(result));
        console::puts(", exit code ");
        console::put_hex(code);
        console::puts(" ");
        console::puts(message.view());
        console::puts("\n");
        const wayland::DxgImageDraws draws = wayland::dxg_image_draws();      // (how the desktop showed Wayland GPU buffers meanwhile)
        const dxgk::WorkCounts work = dxgk::work_counts();      // (who ran the Direct3D work: docs/GpuScheduling.md)
        const opengl::GlWorkCounts gl_work = opengl::gl_work_counts();      // (who ran the OpenGL streams: docs/OpenGL.md, "The worker")
        console::puts("autorun: opengl streams run by the worker ");
        console::put_dec(static_cast<int64_t>(gl_work.handed_over));
        console::puts(", by the programs' own calls ");
        console::put_dec(static_cast<int64_t>(gl_work.waited_for));
        console::puts(" (");
        console::put_dec(static_cast<int64_t>(gl_work.queue_full));
        console::puts(" for a full queue)\n");
        {
          // (what the Venus device wrote for it: docs/Venus.md)
          const graphics::VenusWorkCounts venus = graphics::venus_work_counts();
          static constexpr const char* kNames[graphics::VenusWorkCounts::kCount] = {"draws ", ", sets written ", ", descriptors ", ", sets bound ", ", constant blocks ", ", sets found written ",
                                                                                   ", submits ", ", in the middle ", ", waits for a slot ", ", for a fence "};
          console::puts("autorun: venus ");
          for (uint32_t i = 0; i < graphics::VenusWorkCounts::kCount; ++i) {
            console::puts(kNames[i]);
            console::put_dec(static_cast<int64_t>(venus.counts[i]));
          }
          console::puts("\n");
        }
        console::puts("autorun: direct3d pieces ");
        console::put_dec(static_cast<int64_t>(work.pieces));
        console::puts(", run by callers ");
        console::put_dec(static_cast<int64_t>(work.pieces_by_callers));
        console::puts(" in ");
        console::put_dec(static_cast<int64_t>(work.calls_that_waited));
        console::puts(" calls, ms ");
        console::put_dec(static_cast<int64_t>(work.caller_ns / 1000000));
        console::puts(", handed over ");
        console::put_dec(static_cast<int64_t>(work.handed_over));
        console::puts(", refused ");
        console::put_dec(static_cast<int64_t>(work.handed_over_refused));
        console::puts(", buffer writes ");
        console::put_dec(static_cast<int64_t>(work.buffer_writes));
        console::puts(" in ");
        console::put_dec(static_cast<int64_t>(work.buffer_write_calls));
        console::puts(" calls, KiB ");
        console::put_dec(static_cast<int64_t>(work.buffer_write_bytes / 1024));
        console::puts("\n");
        const process::win32k::pictures::Counts shown = process::win32k::pictures::counts();      // (how the desktop showed what Direct3D programs presented)
        console::puts("autorun: window pictures drawn in place ");
        console::put_dec(static_cast<int64_t>(shown.in_place));
        console::puts(", through the surface ");
        console::put_dec(static_cast<int64_t>(shown.from_cpu));
        console::puts("\n");
        console::puts("autorun: wayland GPU buffer draws in place ");
        console::put_dec(static_cast<int64_t>(draws.in_place));
        console::puts(", from the CPU ");
        console::put_dec(static_cast<int64_t>(draws.from_cpu));
        console::puts("\n");
        end_unattended_run(*a.shell, result == desktop::RunResult::Exited && code == 0);
      }
    };
    static AutoRun autorun{&shared_allocator, &explorer_files.file_system(), &desktop};
    kernel::detach(kernel::spawn(&AutoRun::main, &autorun, "autorun"));
#endif
#ifdef TCOS_INSTALLER_SELFTEST
    // The build asked for the installer to be tried (tests/installer_qemu.sh): the system is installed, through the same host the wizard uses, on
    // the first disk it offers ("system" copies the system only, "everything" the user's files too), and the new volumes are looked at once they
    // are mounted again. The test then starts the machine from that disk alone.
    struct InstallerSelfTest {
      allocators::IAllocator* allocator;
      SystemInstallHost* host;
      filesystem::IFileSystem* files;
      filesystem::MountTable* mounts;
      hardware::SystemStorageDevices* storage;
      desktop::Desktop* shell;
      class Progress final : public install::IInstallObserver {
       public:
        void stage(install::Stage stage) override {
          static const char* const kNames[] = {"measuring", "partitioning", "formatting the EFI system partition", "formatting the primary partition",
                                               "copying", "finishing", "done"};
          console::puts("installer-selftest: stage ");
          console::puts(kNames[static_cast<uint8_t>(stage)]);
          console::puts("\n");
        }
      };
      static void main(void* argument) {
        InstallerSelfTest& t = *static_cast<InstallerSelfTest*>(argument);
        kernel::sleep_ms(3000);   // (the desktop and the volumes settle)
        uint32_t root = 0;
        if (t.mounts->root_owner(&root))
          for (uint32_t i = 0; i < t.storage->count(); ++i)
            if (t.storage->id(i) == root) {
              console::puts("installer-selftest: the system runs from disk ");
              console::put_dec(root);
              console::puts(" ");
              console::puts(t.storage->at(i)->name());
              console::puts(t.storage->at(i)->info().removable ? " (removable)\n" : "\n");
            }
        List<desktop::InstallDisk> disks(*t.allocator);
        bool passed = t.host->list_disks(&disks);
        if (passed && disks.empty()) {
          // (the last start of tests/installer_qemu.sh: the installed disk alone, nothing to install on)
          console::puts("installer-selftest: no disk to install on\ninstaller-selftest: PASSED\n");
          end_unattended_run(*t.shell, true);
          return;
        }
        for (const desktop::InstallDisk& d : disks.view()) {
          console::puts("installer-selftest: disk ");
          console::put_dec(d.id);
          console::puts(" ");
          console::puts(d.name.view());
          console::puts(", ");
          console::put_dec(static_cast<int64_t>(d.bytes >> 20));
          console::puts(d.removable ? " MiB, removable" : " MiB");
          console::puts(d.contents.empty() ? "\n" : ", holds ");
          if (!d.contents.empty()) {
            console::puts(d.contents.view());
            console::puts("\n");
          }
        }
        if (passed) {
          const desktop::InstallDisk target = disks[0];
          desktop::InstallOptions options;
          options.copy_everything = StringView(TCOS_INSTALLER_SELFTEST) == StringView("everything");
          options.boot_entry = t.host->can_write_boot_entries();
          Progress progress;
          install::InstallResult result(*t.allocator);
          desktop::InstallOutcome outcome;
          const install::InstallStatus status = t.host->install(target.id, options, progress, &result, &outcome);
          passed = status == install::InstallStatus::Ok && (!options.boot_entry || outcome.boot_entry_written);
          // The disk was mounted again: its two new volumes hold the boot program and the system folders.
          bool boot_program = false, system32 = false;
          for (uint32_t m = 0; m < t.mounts->count(); ++m) {
            FixedString<filesystem::MountTable::kMaxName + 1> name;
            uint32_t owner = 0;
            if (!t.mounts->name_at(m, &name) || !t.mounts->owner_of(name.view(), &owner) || owner != target.id) continue;
            String path(*t.allocator);
            filesystem::DirectoryEntry entry;
            if (path.assign("/") && path.append(name.view()) && path.append("/EFI/BOOT/BOOTX64.EFI") && t.files->stat(path.view(), &entry) == filesystem::Status::Ok)
              boot_program = true;
            if (path.assign("/") && path.append(name.view()) && path.append(filesystem::layout::kWindowsSystem32) &&
                t.files->stat(path.view(), &entry) == filesystem::Status::Ok)
              system32 = true;
          }
          console::puts(boot_program ? "installer-selftest: the new EFI system partition holds the boot program\n"
                                     : "installer-selftest: the boot program is missing on the new disk\n");
          console::puts(system32 ? "installer-selftest: the new primary partition holds System32\n"
                                 : "installer-selftest: System32 is missing on the new disk\n");
          passed = passed && boot_program && system32;
        }
        console::puts(passed ? "installer-selftest: PASSED\n" : "installer-selftest: FAILED\n");
        end_unattended_run(*t.shell, passed);
      }
    };
    static InstallerSelfTest installer_selftest{&shared_allocator, &install_host, &explorer_files.file_system(), &explorer_files.mounts(), &storage, &desktop};
    kernel::detach(kernel::spawn(&InstallerSelfTest::main, &installer_selftest, "installer-selftest"));
#endif
#ifdef TCOS_APPMAN_SELFTEST
    // The build asked for the App Manager's whole path to be tried (tests/appman_qemu.sh): once the network is up, AppMan's catalog and the application
    // TCOS_APPMAN_SELFTEST are fetched and installed with the kernel's HTTP client, and what happened goes to the debug console.
    struct AppManSelfTest {
      allocators::IAllocator* allocator;
      filesystem::IFileSystem* files;
      desktop::appman::HttpNetwork* network;
      desktop::Desktop* shell;      // (shut down when an unattended run ends: end_unattended_run)
      static void main(void* argument) {
        AppManSelfTest& t = *static_cast<AppManSelfTest*>(argument);
        String list(*t.allocator);
        bool fetched = false;
        for (uint32_t attempt = 0; attempt < 30 && !fetched; ++attempt) {      // (DHCP may take a while)
          kernel::sleep_ms(2000);
          fetched = t.network->fetch(desktop::appman::kCatalogUrl, desktop::appman::kMaxCatalogBytes, &list);
        }
        desktop::appman::Catalog catalog(*t.allocator);
        console::puts("appman-selftest: catalog ");
        console::puts(fetched && catalog.parse(list.view()) ? "ok, " : "FAILED, ");
        console::put_dec(static_cast<int64_t>(catalog.count()));
        console::puts(" applications (");
        console::puts(t.network->last_error());
        console::puts(")\n");
        desktop::appman::Installer installer(*t.allocator, *t.files, *t.network);
        desktop::appman::Progress progress;
        String detail(*t.allocator);
        const desktop::appman::Result r = installer.install(TCOS_APPMAN_SELFTEST, &progress, &detail);
        console::puts("appman-selftest: install " TCOS_APPMAN_SELFTEST ": ");
        console::puts(desktop::appman::result_name(r));
        console::puts(" (");
        console::puts(detail.view());
        console::puts("; ");
        console::puts(t.network->last_error());
        console::puts("), ");
        console::put_dec(static_cast<int64_t>(progress.done));
        console::puts(" bytes\n");
        List<desktop::InstalledApp> apps(*t.allocator);
        if (desktop::find_installed_apps(*t.files, *t.allocator, &apps))
          for (const desktop::InstalledApp& app : apps.view()) {
            console::puts("appman-selftest: start menu: ");
            console::puts(app.label.view());
            console::puts(" -> ");
            console::puts(app.program.view());
            console::puts("\n");
          }
        console::puts(r == desktop::appman::Result::Ok ? "appman-selftest: PASSED\n" : "appman-selftest: FAILED\n");
        end_unattended_run(*t.shell, r == desktop::appman::Result::Ok);
      }
    };
    static AppManSelfTest appman_selftest{&shared_allocator, &explorer_files.file_system(), &appman_network, &desktop};
    kernel::detach(kernel::spawn(&AppManSelfTest::main, &appman_selftest, "appman-selftest"));
#endif
#ifdef TCOS_ASSISTANT_SELFTEST
    // The build asked for the Assistant's whole path to be tried (tests/assistant_qemu.sh): once the network is up, the model TCOS_ASSISTANT_SELFTEST is fetched
    // (or found on the disk, from a run before), asked two questions in the Assistant's window, and what it said goes to the debug console.
    struct AssistantSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;      // (shut down when an unattended run ends: end_unattended_run)
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("assistant-selftest: ");
        for (StringView t : {a, b, c}) console::puts(t);
        console::puts("\n");
      }
      // Waits until `done(status)`; says what is going on every few seconds. False after `seconds`.
      bool wait(ai::Assistant& assistant, uint32_t seconds, bool (*done)(const ai::AssistantStatus&)) {
        for (uint32_t i = 0; i < seconds * 5; ++i) {
          ai::AssistantStatus s(*allocator);
          if (!assistant.status(&s)) return false;
          if (s.activity == ai::Activity::Asking) assistant.answer_question(true);
          if (done(s)) return true;
          if (i % 50 == 49) {
            String line(*allocator);
            (void)(line.append("... activity ") && line.append_uint(static_cast<uint32_t>(s.activity)) && line.append(", ") && line.append_uint(s.permille / 10) && line.append("%, ") && line.append_uint(s.done >> 20) && line.append(" of ") &&
                   line.append_uint(s.total >> 20) && line.append(" MB"));
            say(line);
          }
          kernel::sleep_ms(200);
        }
        return false;
      }
      bool ask(ai::Assistant& assistant, StringView question, StringView wanted, ArrayView<const String> files = {}) {
        say("question: ", question);
        if (!assistant.send(question, files)) return say("not taken"), false;
        const bool ended = wait(assistant, 600, [](const ai::AssistantStatus& s) { return !s.busy; });
        ai::AssistantStatus s(*allocator);
        if (!ended || !assistant.status(&s)) return say("no answer in time"), false;
        bool found = false;
        assistant.with_messages([&](ai::ConversationView all) {
          uint64_t first = all.size();
          while (first > 0 && all[first - 1]->role != ai::ChatMessage::Role::User) --first;
          for (const UniquePointer<ai::ChatMessage>& m : all.subview(first, all.size() - first)) {
            for (const ai::ToolCall& call : m->calls.view()) say("tool call: ", call.name);
            say(m->role == ai::ChatMessage::Role::Tool ? "tool result: " : "answer: ", m->text);
            found |= m->text.view().contains(wanted);
          }
        });
        String line(*allocator);
        (void)(line.append("device ") && line.append(s.device) && line.append(", ") && line.append_uint(static_cast<uint64_t>(s.tokens_per_second * 10)) && line.append(" tokens in 10 s, context ") && line.append_uint(s.used) && line.append("/") &&
               line.append_uint(s.context) && line.append(", on the device ") && line.append_uint(s.weights.device_bytes >> 20) && line.append(" of ") && line.append_uint(s.weights.model_bytes >> 20) && line.append(" MB, brought meanwhile ") && line.append_uint(s.weights.bytes_streamed >> 20) && line.append(" MB"));
        say(line);
        if (!s.error.empty()) say("error: ", s.error);
        return found && s.error.empty();
      }
      // The tools for applications, without a model: a calculation is clicked, a text typed and thrown away.
      bool use(const ai::ApplicationAction& action, StringView wanted) {
        String out(*allocator);
        const bool works = shell->assistant_applications().run(action, 6000, nullptr, &out);
        if (works && out.view().contains(wanted)) return true;
        say("an application did not do what it should: ", out);
        return false;
      }
      bool work_applications() {
        using Action = ai::ApplicationAction;
        const auto action = [](Action::Kind kind, StringView window, StringView control = StringView(), StringView text = StringView()) {
          Action a;
          a.kind = kind, a.window = window, a.control = control, a.text = text;
          return a;
        };
        ai::IApplications& applications = shell->assistant_applications();
        String out(*allocator);
        if (!applications.list_available(&out) || !out.view().contains("Calculator\n")) return say("no applications"), false;
        out.clear();
        if (!applications.open("Calculator", &out)) return say("the calculator did not open: ", out), false;
        for (const StringView key : {"1", "2", "*", "1", "2", "="})
          if (!use(action(Action::Kind::Click, "Calculator", key), "Clicked.")) return false;
        if (!use(action(Action::Kind::Look, "Calculator"), "value \"144\"") || !use(action(Action::Kind::Press, "Calculator", StringView(), "escape 9 - 2 enter"), "Pressed.") ||
            !use(action(Action::Kind::Look, "Calculator"), "value \"7\"") || !use(action(Action::Kind::Close, "Calculator"), "Closed."))
          return false;
        out.clear();
        if (!applications.open("Text Editor", &out)) return say("the editor did not open: ", out), false;
        if (!use(action(Action::Kind::Type, "Text Editor", StringView(), "Typed by the assistant.\nTwo lines."), "Typed by the assistant. Two lines.")) return false;
        out.clear();
        if (applications.run(action(Action::Kind::Close, "Text Editor"), 6000, nullptr, &out)) return say("the editor threw a text away without asking"), false;
        const uint64_t from = out.view().rfind('['), to = out.view().rfind(']');
        if (from == StringView::npos || to == StringView::npos || to < from) return say("no question: ", out), false;
        if (!use(action(Action::Kind::Click, out.view().substr(from, to + 1 - from), "Don't Save"), "Clicked.")) return false;
        out.clear();
        if (!applications.list_open(&out)) return false;
        say("applications: worked; open now: ", out);
        return true;
      }
      bool run() {
        if (!work_applications()) return false;
        shell->open_assistant();
        ai::Assistant* assistant = shell->assistant().assistant();
        if (!assistant) return say("no assistant"), false;
        bool there = false;
        for (uint32_t attempt = 0; attempt < 10 && !there; ++attempt) {      // (DHCP may take a while)
          List<ai::ModelRecord> finished(*allocator);
          List<ai::ModelStore::Unfinished> unfinished(*allocator);
          if (!assistant->models(&finished, &unfinished)) return false;
          for (const ai::ModelRecord& m : finished.view()) there |= m.name == StringView(TCOS_ASSISTANT_SELFTEST);
          if (there) break;
          kernel::sleep_ms(3000);
          if (!assistant->download(TCOS_ASSISTANT_SELFTEST)) return say("the download was not taken"), false;
          const bool ended = wait(*assistant, 1800, [](const ai::AssistantStatus& s) { return s.download.empty(); });
          ai::AssistantStatus s(*allocator);
          if (!ended || !assistant->status(&s)) return say("the download did not end"), false;
          say("download: ", s.download_result);
          there = !s.download_failed;
        }
        if (!there) return false;
        if (!assistant->choose_model(TCOS_ASSISTANT_SELFTEST)) return say("the model cannot be chosen"), false;
        (void)wait(*assistant, 600, [](const ai::AssistantStatus& s) { return !s.busy; });
        ai::AssistantSettings settings(*allocator);
        if (!assistant->settings(&settings)) return false;
        settings.only_processor = TCOS_ASSISTANT_SELFTEST_CPU;
        settings.device_memory = uint64_t{TCOS_ASSISTANT_SELFTEST_MEMORY} << 20;
        (void)assistant->change_settings(settings);
        (void)wait(*assistant, 600, [](const ai::AssistantStatus& s) { return !s.busy; });
        bool passed = ask(*assistant, "What is the capital of France? Answer in one short sentence.", "Paris");
        ai::AssistantStatus s(*allocator);
        if (!assistant->status(&s)) return false;
        if (s.model_has_tools) passed = ask(*assistant, "Use the calculate tool: what is 1234 * 5678?", "7006652") && passed;
        if (s.model_takes_pictures) {      // (a model that sees: a red circle beside a blue square)
          media::Image picture(*allocator);
          ByteBuffer png(*allocator);
          List<String> files(*allocator);
          String path(*allocator);
          if (!picture.create(400, 300)) return false;
          const ArrayView<uint32_t> pixels = picture.frame(0);
          for (int32_t y = 0; y < 300; ++y)
            for (int32_t x = 0; x < 400; ++x) {
              const bool circle = (x - 110) * (x - 110) + (y - 150) * (y - 150) < 70 * 70, square = x >= 230 && x < 350 && y >= 90 && y < 210;
              pixels[static_cast<uint64_t>(y) * 400 + static_cast<uint64_t>(x)] = circle ? 0xFFE02020 : square ? 0xFF2040E0 : 0xFFFFFFFF;
            }
          if (!media::encode_png(picture, 6, &png) || !assistant->keep_picture(png.view(), &path) || !files.push_back(util::move(path))) return say("the picture could not be made"), false;
          assistant->new_chat();
          (void)wait(*assistant, 60, [](const ai::AssistantStatus& t) { return !t.busy && t.messages == 0; });
          passed = ask(*assistant, "What shapes and colors are in this picture?", "red", files.view()) && passed;
        }
        return passed;
      }
      static void main(void* argument) {
        AssistantSelfTest& t = *static_cast<AssistantSelfTest*>(argument);
        const bool passed = t.run();
        kernel::sleep_ms(1500);      // (the window shows the end, for a picture of it)
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static AssistantSelfTest assistant_selftest{&shared_allocator, &desktop};
    kernel::detach(kernel::spawn(&AssistantSelfTest::main, &assistant_selftest, "assistant-selftest"));
#endif
#ifdef TCOS_MAPS_SELFTEST
    // The build asked for the whole path of Maps to be tried (tests/maps_qemu.sh): once the network is up, the overview of the world, the map TCOS_MAPS_SELFTEST
    // and a small area cut out of the map of the world are fetched (or found on the disk, from a run before), shown and searched, and the area is deleted again.
    struct MapsSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("maps-selftest: ");
        for (StringView t : {a, b, c}) console::puts(t);
        console::puts("\n");
      }
      // The finished map of that title: its file's name.
      bool find(StringView title, String* file) {
        bool there = false;
        shell->maps().service()->with_maps([&](ArrayView<const UniquePointer<maps::MapRecord>> all) {
          for (const UniquePointer<maps::MapRecord>& r : all)
            if (r->finished && (r->title == title || r->offer == title)) there = file->assign(r->file);
        });
        return there;
      }
      // Until nothing is being done any more. False after `seconds`.
      bool wait(uint32_t seconds) {
        for (uint32_t i = 0; i < seconds * 4; ++i) {
          maps::MapStatus s(*allocator);
          if (!shell->maps().service()->status(&s)) return false;
          if (i >= 2 && s.job.empty() && s.waiting == 0 && !s.searching && !s.measuring && !shell->maps().map().painting()) return true;
          if (i % 40 == 39) {
            String done(*allocator), total(*allocator);
            (void)(desktop::format_size(s.done, &done) && desktop::format_size(s.total, &total));
            say("... ", s.job, done), say("    of ", total);
          }
          kernel::sleep_ms(250);
        }
        return false;
      }
      bool fetch(StringView title, bool (*ask)(maps::MapService&)) {
        String file(*allocator);
        for (uint32_t attempt = 0; attempt < 10 && !find(title, &file); ++attempt) {      // (DHCP may take a while)
          kernel::sleep_ms(3000);
          if (!ask(*shell->maps().service())) return say("not taken: ", title), false;
          if (!wait(1800)) return say("the download did not end: ", title), false;
          maps::MapStatus s(*allocator);
          if (shell->maps().service()->status(&s)) say(s.result, " ", s.detail);
        }
        return find(title, &file);
      }
      bool look_for(StringView name) {
        desktop::MapsWindow& w = shell->maps();
        (void)w.search_box().set_text(name);
        if (!w.search() || !wait(60)) return say("no search: ", name), false;
        kernel::sleep_ms(500);      // (the window goes there)
        (void)wait(60);
        String first(*allocator), names(*allocator);
        const bool found = w.results().item_text(0, 0, &first);
        (void)w.map().names(&names);
        const bool shown = names.view().contains(name);
        say(name, found ? " found: " : " not found", first);
        say(shown ? "on the map: " : "not on the map: ", name);
        return found && first.view().contains(name) && shown;
      }
      bool run() {
        desktop::MapsWindow& w = shell->maps();
        shell->open_maps();
        if (!w.service()) return say("no service"), false;
        if (!fetch("World overview", [](maps::MapService& s) { return s.download_world(); })) return false;
        if (!fetch(TCOS_MAPS_SELFTEST, [](maps::MapService& s) { return s.download_offer(TCOS_MAPS_SELFTEST); })) return false;
        // Vaduz and around, out of the map of the world.
        static constexpr maps::GeoBounds kArea{9.49, 47.12, 9.55, 47.16};
        String file(*allocator);
        if (find("Vaduz", &file) && (!w.service()->remove(file) || !wait(30))) return false;
        if (!w.service()->measure(kArea) || !wait(120)) return say("the area was not measured"), false;
        const maps::AreaSizes sizes = w.service()->sizes();
        String size(*allocator);
        (void)desktop::format_size(sizes.bytes[sizes.max_zoom], &size);
        say("the area: ", sizes.result == maps::MapResult::Ok ? StringView("measured, ") : maps::result_text(sizes.result), size);
        if (!fetch("Vaduz", [](maps::MapService& s) { return s.download_area("Vaduz", kArea, 15); })) return false;
        bool passed = look_for("Vaduz");
        // It can be deleted although it is on the screen.
        if (!find("Vaduz", &file) || !w.service()->remove(file)) return false;
        kernel::sleep_ms(1000);
        (void)wait(30);
        String path(*allocator);
        filesystem::DirectoryEntry info;
        (void)(path.assign(filesystem::layout::kMapsFolder) && path.append("/") && path.append(file) && path.append(".pmtiles"));
        const bool gone = files->stat(path, &info) != filesystem::Status::Ok;
        say(gone ? "deleted" : "still on the disk");
        passed = look_for("Honolulu") && passed && gone;
        return passed;
      }
      filesystem::IFileSystem* files;
      static void main(void* argument) {
        MapsSelfTest& t = *static_cast<MapsSelfTest*>(argument);
        const bool passed = t.run();
        kernel::sleep_ms(1500);      // (the window shows the end, for a picture of it)
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static MapsSelfTest maps_selftest{&shared_allocator, &desktop, &explorer_files.file_system()};
    kernel::detach(kernel::spawn(&MapsSelfTest::main, &maps_selftest, "maps-selftest"));
#endif
#ifdef TCOS_KNOWLEDGE_SELFTEST
    // The build asked for the whole path of the Knowledge Base to be tried (tests/knowledge_qemu.sh): once the network is up, the library
    // TCOS_KNOWLEDGE_SELFTEST is fetched from the Kiwix project (or found on the disk, from a run before), searched and read.
    struct KnowledgeSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("knowledge-selftest: ");
        for (StringView part : {a, b, c}) console::puts(part);
        console::puts("\n");
      }
      desktop::KnowledgeWindow& window() const { return shell->knowledge_base(); }
      bool find(StringView offer, String* file) const {
        bool there = false;
        window().service()->with_books([&](ArrayView<const UniquePointer<knowledge::KnowledgeRecord>> all) {
          for (const UniquePointer<knowledge::KnowledgeRecord>& r : all)
            if (r->finished && !r->broken && r->offer == offer) there = file->assign(r->file);
        });
        return there;
      }
      // Until nothing is being done any more. False after `seconds`.
      bool wait(uint32_t seconds) const {
        for (uint32_t i = 0; i < seconds * 4; ++i) {
          knowledge::KnowledgeStatus s(*allocator);
          if (!window().service()->status(&s)) return false;
          if (i >= 4 && s.job.empty() && s.waiting == 0 && !s.searching && !window().reader().loading()) return true;
          if (i % 40 == 39) {
            String done(*allocator);
            (void)desktop::format_size(s.done, &done);
            say("... ", s.job, done);
          }
          kernel::sleep_ms(250);
        }
        return false;
      }
      bool shows(StringView title) const {
        String shown(*allocator);
        (void)shown.assign(window().reader().page_title());
        say("shown: ", shown, window().reader().address());
        return shown.view().contains(title);
      }
      bool run() const {
        desktop::KnowledgeWindow& w = window();
        shell->open_knowledge();
        if (!w.service()) return say("no service"), false;
        constexpr StringView kOffer = TCOS_KNOWLEDGE_SELFTEST;
        String file(*allocator), first(*allocator);
        for (uint32_t attempt = 0; attempt < 10 && !find(kOffer, &file); ++attempt) {      // (DHCP may take a while)
          kernel::sleep_ms(3000);
          if (!w.service()->download(kOffer)) return say("not taken: ", kOffer), false;
          if (!wait(1800)) return say("the download did not end"), false;
          knowledge::KnowledgeStatus s(*allocator);
          if (w.service()->status(&s)) say(s.result, " ", s.detail);
        }
        if (!find(kOffer, &file)) return false;
        say("here: ", file);
        if (!w.open_library(file) || !wait(60)) return say("the first page did not open"), false;
        bool passed = !w.reader().address().empty();
        (void)shows({});
        (void)w.search_box().set_text("paracetamol for children");
        if (!w.search() || !wait(60)) return say("no search"), false;
        kernel::sleep_ms(2000);      // (the best page is opened, and the excerpts arrive)
        if (!wait(60)) return say("the page did not open"), false;
        (void)w.results().item_text(0, 0, &first);
        say("found: ", first), say("excerpt: ", w.excerpt()), say("status: ", w.status());
        passed = first.view().contains("aracetamol") && w.excerpt().contains("aracetamol") && shows("aracetamol") && w.reader().script_errors() == 0 && passed;
        if (w.reader().script_errors()) say("scripts: ", w.reader().script_log());
        // Words as they stand, and on the page: larger, with every place of a word marked.
        (void)w.search_box().set_text("\"every 4 to 6 hours\"");
        if (!w.search() || !wait(60)) return say("no phrase search"), false;
        kernel::sleep_ms(2000);
        if (!wait(60)) return say("the page with the phrase did not open"), false;
        say("phrase: ", w.excerpt()), say("status: ", w.status());
        passed = w.excerpt().contains("every 4 to 6 hours") && passed;
        w.reader().set_zoom(150);
        kernel::sleep_ms(3000);
        String picked(*allocator), places(*allocator);
        bool marked = false;
        {
          gui::UiGuard lock(&w.reader());
          gui::PageView& page = w.reader().page();
          w.reader().show_find();
          (void)w.reader().find_bar().box().set_text("hours");
          marked = page.find_count() > 0 && page.picture() && page.picture()->zoom == 150 && page.selected_text(&picked) && picked.view().equals_ignore_case("hours");
          (void)places.append_uint(page.find_count());
        }
        say("on the page: ", places, marked ? " places" : " places, but not marked");
        return passed && marked;
      }
      static void main(void* argument) {
        KnowledgeSelfTest& t = *static_cast<KnowledgeSelfTest*>(argument);
        const bool passed = t.run();
        kernel::sleep_ms(1500);      // (the window shows the end, for a picture of it)
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static KnowledgeSelfTest knowledge_selftest{&shared_allocator, &desktop};
    kernel::detach(kernel::spawn(&KnowledgeSelfTest::main, &knowledge_selftest, "knowledge-selftest"));
#endif
#ifdef TCOS_EDUCATION_SELFTEST
    // The build asked for the whole path of Education to be tried (tests/education_qemu.sh): once the network is up, the table of contents of the channel
    // TCOS_EDUCATION_SELFTEST is fetched from Kolibri Studio (or found on the disk, from a run before), then the smallest lesson of each kind in it, and each is
    // opened. The lines "shown" are for pictures.
    struct EducationSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("education-selftest: ");
        for (StringView part : {a, b, c}) console::puts(part);
        console::puts("\n");
      }
      desktop::EducationWindow& window() const { return shell->education_window(); }
      // Until nothing is being done any more. False after `seconds`.
      bool wait(uint32_t seconds) const {
        for (uint32_t i = 0; i < seconds * 4; ++i) {
          education::EducationStatus s(*allocator);
          if (!window().service()->status(&s)) return false;
          if (i >= 4 && s.job.empty() && !s.asking && (s.waiting == 0 || s.stopped)) return true;
          if (i % 40 == 39) {
            String done(*allocator);
            (void)desktop::format_size(s.done, &done);
            say("... ", s.job, done);
          }
          kernel::sleep_ms(250);
        }
        return false;
      }
      bool lesson(const SharedPointer<education::Channel>& channel, education::Kind kind) const {
        desktop::EducationWindow& w = window();
        education::CourseService& service = *w.service();
        const StringView name = education::kind_name(kind);
        education::Lesson best;
        uint64_t least = 0;
        for (uint32_t i = 0; i < channel->nodes().size(); ++i) {
          const education::Node& n = channel->node(i);
          if (n.kind != kind || n.for_teachers || n.file_count == 0) continue;
          const uint64_t bytes = service.amount(*channel, i).bytes;
          if (best.channel && bytes >= least) continue;
          best = {channel, i};
          least = bytes;
        }
        if (!best.channel) return true;      // (none of that kind)
        say(name, ": ", best.title());
        if (!service.is_here(best) && (!service.download(*channel, best.index) || !wait(900) || !service.is_here(best))) return say(name, " did not arrive"), false;
        if (!w.open_lesson(best)) return say(name, " was not opened"), false;
        const uint64_t before = service.study(best).seconds;
        bool good = false;
        for (uint32_t i = 0; i < 120 && !good; ++i) {
          kernel::sleep_ms(500);
          good = w.document().visible() ? w.document().page_count() > 0 : !w.reader().loading() && !w.reader().page_title().empty();
        }
        kernel::sleep_ms(3000);      // (its scripts, and for a picture)
        if (good && (kind == education::Kind::Video || kind == education::Kind::Audio)) {      // played as with the space bar, until the player has said that it was
          {
            gui::UiGuard lock(&w);
            gui::KeyArgs press;
            press.usage = hardware::key::kSpace;
            press.character = ' ';
            (void)w.reader().page().on_key(press);
          }
          good = false;
          for (uint32_t i = 0; i < 80 && !good; ++i) {
            kernel::sleep_ms(500);
            good = service.study(best).seconds > before;
          }
          if (!good) say(name, " did not play");
        }
        if (w.reader().script_errors()) say("scripts: ", w.reader().script_log()), good = false;
        say(good ? "shown: " : "not shown: ", name);
        kernel::sleep_ms(1000);
        return good;
      }
      bool run() const {
        desktop::EducationWindow& w = window();
        shell->open_education();
        if (!w.service()) return say("no service"), false;
        education::Id id;
        if (!education::parse_id(TCOS_EDUCATION_SELFTEST, &id)) return say("that is no channel"), false;
        (void)wait(60);
        for (uint32_t attempt = 0; attempt < 10 && !w.service()->channel(id); ++attempt) {      // (DHCP may take a while)
          kernel::sleep_ms(3000);
          if (!w.service()->add_channel(id, "The channel") || !wait(900)) return say("the table of contents did not arrive"), false;
          education::EducationStatus s(*allocator);
          if (w.service()->status(&s)) say(s.result, " ", s.detail);
        }
        const SharedPointer<education::Channel> channel = w.service()->channel(id);
        if (!channel) return false;
        String count(*allocator);
        (void)count.append_uint(channel->nodes().size());
        say("here: ", channel->name(), ", nodes: "), say(count);
        bool passed = true;
        for (const education::Kind kind : {education::Kind::Document, education::Kind::Exercise, education::Kind::App, education::Kind::Audio, education::Kind::Video}) passed = lesson(channel, kind) && passed;
        return passed;
      }
      static void main(void* argument) {
        EducationSelfTest& t = *static_cast<EducationSelfTest*>(argument);
        const bool passed = t.run();
        kernel::sleep_ms(1500);
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static EducationSelfTest education_selftest{&shared_allocator, &desktop};
    kernel::detach(kernel::spawn(&EducationSelfTest::main, &education_selftest, "education-selftest"));
#endif
#ifdef TCOS_BROWSER_SELFTEST
    // The build asked for the web browser to be tried as a user uses it (tests/browser_qemu.sh): its test pages (desktop::run_browser_selftest) are opened in a
    // browser window and driven with the mouse and the keyboard.
    struct BrowserSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      filesystem::IFileSystem* files;
      static void main(void* argument) {
        BrowserSelfTest& t = *static_cast<BrowserSelfTest*>(argument);
        kernel::sleep_ms(3000);      // (the desktop settles)
        const bool passed = desktop::run_browser_selftest(*t.shell, *t.files, *t.allocator, [](StringView text) { console::puts(text); });
        kernel::sleep_ms(1500);
        console::puts(passed ? "browser-selftest: PASSED\n" : "browser-selftest: FAILED\n");
        end_unattended_run(*t.shell, passed);
      }
    };
    static BrowserSelfTest browser_selftest{&shared_allocator, &desktop, &explorer_files.file_system()};
    kernel::detach(kernel::spawn(&BrowserSelfTest::main, &browser_selftest, "browser-selftest"));
#endif
#ifdef TCOS_PDF_SELFTEST
    // The build asked for the PDF Viewer to be tried with real files (tests/pdf_qemu.sh): every PDF of the Documents folder is opened as a double click in the
    // file explorer opens it; its first, middle and last pages are shown, a word of it is found, and text is copied. The lines "shown" are for pictures.
    const auto pdf_wait = [](auto&& ready) {
      for (uint32_t i = 0; i < 600; ++i) {
        if (ready()) return true;
        kernel::sleep_ms(50);
      }
      return false;
    };
    using PdfWait = decltype(pdf_wait);
    struct PdfSelfTest {
      PdfWait wait;
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      filesystem::IFileSystem* files;
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("pdf-selftest: ");
        for (StringView part : {a, b, c}) console::puts(part);
        console::puts("\n");
      }
      gui::PdfView& view() const { return shell->pdf_viewer().view(); }
      // Until the page is on the screen as it is meant to be: no work is left, and there is a picture and the text of it.
      bool shows(uint32_t page) const {
        return wait([&] {
          bool drawn = false;
          view().pages().images(page, [&](const SharedPointer<document::pdf::PdfPages::Image>&) { drawn = true; });
          return drawn && view().pages().contents(page) && view().pages().idle();
        });
      }
      bool look_through(StringView path) const {
        using State = document::pdf::PdfPages::State;
        const uint64_t start = hardware::uptime_us();
        if (!desktop::Desktop::can_show(path) || !shell->open_path(path)) return say("not opened: ", path), false;
        if (!wait([&] { return shell->pdf_viewer().path() == path && view().pages().status().state != State::Reading; }) || view().pages().status().state != State::Ready)
          return say("not read: ", path), false;
        kernel::sleep_ms(200);      // (the window takes the new document in)
        const uint32_t pages = view().page_count();
        if (!shows(0)) return say("the first page is missing: ", path), false;
        console::puts("  pages: "), console::put_dec(pages), console::puts(", milliseconds to the first: "), console::put_dec(static_cast<int64_t>((hardware::uptime_us() - start) / 1000)), console::puts("\n");
        say("shown ", path);
        kernel::sleep_ms(1500);
        bool passed = true;
        for (const uint32_t page : {pages / 2, pages - 1}) {
          if (page == 0) continue;
          shell->window().locked([&] { (void)view().go_to_page(page); });
          kernel::sleep_ms(200);
          if (!shows(page)) say("a page is missing: ", path), passed = false;
          if (page != pages - 1) say("shown ", path, ", the middle"), kernel::sleep_ms(1500);
        }
        // A long word of the first page, found from the start.
        shell->window().locked([&] { (void)view().go_to_page(0); });
        kernel::sleep_ms(200);
        if (!shows(0)) return false;
        String word(*allocator);
        const SharedPointer<const document::pdf::PdfPages::Contents> first = view().pages().contents(0);
        for (uint64_t at = 0, end = 0; first && at < first->text.characters().size(); at = end + 1) {
          uint64_t begin = 0;
          first->text.word_at(at, &begin, &end);
          const StringView here = first->text.between(begin, end);
          if (here.size() > word.size() && here.size() < 24) (void)word.assign(here);
          if (end < at) end = at;
        }
        if (word.size() < 3) return say("  (no text)"), passed;
        bool asked = false;
        shell->window().locked([&] { asked = view().find(word, false); });
        const bool found = asked && wait([&] { return !view().found().running && view().has_selection(); });
        const bool copied = found && view().copy() && wait([&] { return view().pages().idle(); });
        kernel::sleep_ms(300);
        say(found && copied ? "  found and copied: " : "  NOT found or copied: ", word);
        return found && copied && passed;
      }
      bool run() const {
        kernel::sleep_ms(2000);
        uint32_t shown = 0;
        bool passed = true;
        UniquePointer<filesystem::IDirectory> folder;
        if (files->open_directory(filesystem::layout::kDocuments, &folder) != filesystem::Status::Ok) return say("no Documents folder"), false;
        for (filesystem::DirectoryEntry e; folder->next(&e) == filesystem::Status::Ok;) {
          if (!desktop::PdfViewer::is_pdf_name(e.name)) continue;
          String path(*allocator);
          if (!path.assign(filesystem::layout::kDocuments) || !path.append("/") || !path.append(e.name)) return false;
          passed = look_through(path) && passed;
          shell->window().locked([&] { shell->pdf_viewer().close(); });      // (the next file gets this window again)
          kernel::sleep_ms(300);
          ++shown;
        }
        return passed && shown != 0;
      }
      static void main(void* argument) {
        PdfSelfTest& t = *static_cast<PdfSelfTest*>(argument);
        const bool passed = t.run();
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static PdfSelfTest pdf_selftest{pdf_wait, &shared_allocator, &desktop, &explorer_files.file_system()};
    kernel::detach(kernel::spawn(&PdfSelfTest::main, &pdf_selftest, "pdf-selftest"));
#endif
#ifdef TCOS_VIDEO_EDITOR_SELFTEST
    // The build asked for the Video Editor to be tried in the real kernel (tests/video_editor_qemu.sh): a clip and a sound made here go into a new project,
    // which is played (its own thread and the mixer) and exported as an MP4 video (its own thread), which is then read back; the project is saved and
    // opened again. The line "shown" is for a picture.
    struct VideoEditorSelfTest {
      allocators::IAllocator* allocator;
      desktop::Desktop* shell;
      filesystem::IFileSystem* files;
      static void say(StringView a, StringView b = StringView(), StringView c = StringView()) {
        console::puts("video-editor-selftest: ");
        for (StringView part : {a, b, c}) console::puts(part);
        console::puts("\n");
      }
      bool put(StringView path, ConstByteView bytes) const {
        UniquePointer<filesystem::IFile> file;
        uint64_t written = 0;
        return files->open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok && file->write(0, bytes, &written) == filesystem::Status::Ok &&
               written == bytes.size() && file->flush() == filesystem::Status::Ok;
      }
      // Three seconds of a 320 x 240 video at 25 frames a second (each frame a little redder) and of a quiet tone.
      bool make_media() const {
        media::Image clip(*allocator);
        if (!clip.create(320, 240, 75)) return false;
        for (uint32_t f = 0; f < 75; ++f) {
          for (uint32_t& p : clip.frame(f)) p = 0xFF000000u | (40 + 2 * f) << 16 | 90 << 8 | 60;
          clip.set_delay_ms(f, 40);
        }
        ByteBuffer y4m(*allocator), wav(*allocator);
        media::AudioData sound(*allocator);
        audio::StreamFormat format;
        format.sample_rate = 48000;
        format.channels = 2;
        if (!media::encode_y4m(clip, &y4m) || !sound.create(format, 3 * 48000)) return false;
        uint32_t phase = 0;
        for (uint64_t i = 0; i + 1 < sound.samples().size(); i += 2, phase = (phase + 1) % 109) {   // (a square wave of about 440 Hz, softly)
          const int16_t v = phase < 55 ? 1500 : -1500;
          sound.samples()[i] = v;
          sound.samples()[i + 1] = v;
        }
        return media::encode_wav(sound, &wav) && put("/Desktop/Video/selftest-clip.y4m", y4m.view()) && put("/Desktop/Video/selftest-tone.wav", wav.view());
      }
      bool run() const {
        kernel::sleep_ms(3000);
        filesystem::DirectoryEntry entry;
        if (files->stat(filesystem::layout::kVideo, &entry) != filesystem::Status::Ok) (void)files->create_directory(filesystem::layout::kVideo);
        if (!make_media()) return say("the media could not be made"), false;
        desktop::VideoEditor* editor = shell->open_video_editor();
        if (!editor) return say("no window"), false;
        desktop::VideoEditor& e = *editor;
        kernel::sleep_ms(1000);
        const uint32_t clip = e.add_media_file("/Desktop/Video/selftest-clip.y4m");
        const uint32_t tone = e.add_media_file("/Desktop/Video/selftest-tone.wav");
        if (!clip || !tone) return say("the media were refused: ", e.status_label().text()), false;
        if (!e.insert_media(clip)) return say("the clip did not go onto the timeline"), false;
        e.go_to(0);
        if (!e.insert_media(tone)) return say("the sound did not go onto the timeline"), false;
        e.go_to(0);
        kernel::sleep_ms(500);
        say("shown: the project");
        // Playing: the playhead moves on its own while the window is drawn.
        e.play();
        if (!e.playing()) return say("it did not play"), false;
        kernel::sleep_ms(1500);
        int64_t at = 0;
        shell->window().locked([&] { at = e.timeline().playhead(); });
        e.pause();
        console::puts("  played to frame "), console::put_dec(at), console::puts("\n");
        if (at < 10) return say("the playhead did not move"), false;
        // Exporting, on the export's own thread.
        videoedit::ExportSettings settings;
        const uint64_t start = hardware::uptime_us();
        if (!e.start_export("/Desktop/Video/selftest.mp4", settings, false)) return say("the export did not start: ", e.status_label().text()), false;
        for (uint32_t i = 0; i < 1200 && e.exporting(); ++i) kernel::sleep_ms(100);
        if (e.exporting()) return say("the export did not end"), false;
        console::puts("  exported frames: "), console::put_dec(e.exported_frames()), console::puts(", milliseconds: "),
            console::put_dec(static_cast<int64_t>((hardware::uptime_us() - start) / 1000)), console::puts("\n");
        const int64_t frames = e.project().duration();   // (3 seconds at the project's frame rate)
        if (e.export_status() != videoedit::ExportStatus::Ok || frames <= 0 || e.exported_frames() != frames)
          return say("the export failed: ", videoedit::export_status_text(e.export_status())), false;
        // The video is read back: a picture track of every frame, of the project's size, and AAC sound.
        {
          UniquePointer<filesystem::IFile> file;
          if (files->open_file("/Desktop/Video/selftest.mp4", filesystem::OpenMode::Read, &file) != filesystem::Status::Ok) return say("the video is not there"), false;
          ByteBuffer bytes(*allocator);
          uint64_t got = 0;
          if (!bytes.append_unwritten(file->size()) || file->read(0, bytes.writable_view(), &got) != filesystem::Status::Ok || got != bytes.size())
            return say("the video could not be read"), false;
          media::Mp4File mp4(*allocator);
          const media::Mp4Track* picture = mp4.open(bytes.view()) ? mp4.find(media::Mp4TrackKind::Video) : nullptr;
          const media::Mp4Track* sound = picture ? mp4.find(media::Mp4TrackKind::Audio) : nullptr;
          const videoedit::ProjectSettings& s = e.project().settings();
          if (!picture || !sound || picture->sample_count != static_cast<uint64_t>(frames) || picture->width != s.width || picture->height != s.height || sound->object_type != 0x40)
            return say("the video is not what was exported"), false;
          console::puts("  bytes: "), console::put_dec(static_cast<int64_t>(bytes.size())), console::puts("\n");
        }
        // Saved and opened again.
        if (!e.save_file("/Desktop/Video/selftest.tcvideo") || e.modified()) return say("the project was not saved"), false;
        if (!e.new_project() || !e.open_file("/Desktop/Video/selftest.tcvideo") || e.project().media_count() != 2 || e.project().duration() != frames)
          return say("the project did not come back"), false;
        // As a Kdenlive project too, and back.
        if (!e.save_file("/Desktop/Video/selftest.kdenlive") || e.modified()) return say("the Kdenlive project was not saved"), false;
        if (!e.new_project() || !e.open_file("/Desktop/Video/selftest.kdenlive") || e.project().media_count() != 2 || e.project().duration() != frames)
          return say("the Kdenlive project did not come back"), false;
        say("kdenlive: saved and opened again");
        e.go_to(40);
        kernel::sleep_ms(1500);
        say("shown: the project again");
        return true;
      }
      static void main(void* argument) {
        VideoEditorSelfTest& t = *static_cast<VideoEditorSelfTest*>(argument);
        const bool passed = t.run();
        kernel::sleep_ms(1000);
        say(passed ? "PASSED" : "FAILED");
        end_unattended_run(*t.shell, passed);
      }
    };
    static VideoEditorSelfTest video_editor_selftest{&shared_allocator, &desktop, &explorer_files.file_system()};
    kernel::detach(kernel::spawn(&VideoEditorSelfTest::main, &video_editor_selftest, "video-editor-selftest"));
#endif
#ifdef TCOS_VPN_SELFTEST
    // The build asked for the VPN's whole path to be tried (tests/vpn_qemu.sh): a WireGuard configuration for the test server on this machine's
    // host (TCOS_VPN_SELFTEST is its endpoint, e.g. 10.0.2.2:51820; tests/WireGuardTestServer.cpp with its published test keys) is imported
    // through VPN Connections as a user would (Import..., OK, a new master password for the private key), connected to, and used: a UDP echo
    // through the tunnel to the server's side (10.66.0.1:7), the padlock closed meanwhile; then disconnected, and the padlock open again.
    struct VpnSelfTest {
      allocators::IAllocator* allocator;
      filesystem::IFileSystem* files;
      desktop::Desktop* shell;
      network::vpn::IVpnControl* vpn;
      network::NetworkStackSet* stacks;

      void say(const char* line) {
        console::puts("vpn-selftest: ");
        console::puts(line);
        console::puts("\n");
      }
      bool wait_state(network::vpn::VpnState want, uint32_t seconds) {
        for (uint32_t i = 0; i < seconds * 10; ++i) {
          if (vpn->status().state == want) return true;
          kernel::sleep_ms(100);
        }
        return vpn->status().state == want;
      }
      bool padlock(desktop::VpnTrayIcon::Look look) {
        for (uint32_t i = 0; i < 30; ++i) {   // (the desktop follows the VPN on its tick)
          bool same = false;
          shell->window().locked([&] { same = shell->vpn_connections().tray_icon().look() == look; });
          if (same) return true;
          kernel::sleep_ms(100);
        }
        return false;
      }
      bool echo() {
        const network::IpAddress server(network::Ipv4Address::make(10, 66, 0, 1));
        network::INetworkStack* stack = stacks->route(server);
        if (!stack || stack == stacks->route_physical(server)) {
          say("the route to 10.66.0.1 does not go through the tunnel");
          return false;
        }
        SharedPointer<network::IUdpSocket> socket = stack->udp_open(0);
        if (!socket) return false;
        static constexpr char kHello[] = "TheoryCraftOS through WireGuard";
        uint8_t reply[128];
        for (uint32_t attempt = 0; attempt < 10; ++attempt) {
          if (!socket->send_to(network::Ipv4Address::make(10, 66, 0, 1), 7, text_as_bytes(kHello))) continue;
          for (uint32_t i = 0; i < 20; ++i) {
            kernel::sleep_ms(100);
            network::Ipv4Address from;
            uint16_t port = 0;
            uint32_t length = 0;
            if (socket->receive_from(ByteView(reply, sizeof(reply)), &from, &port, &length)) {
              socket->close();
              return from == network::Ipv4Address::make(10, 66, 0, 1) && port == 7 && bytes_as_text(ConstByteView(reply, length)).equals(kHello);
            }
          }
        }
        socket->close();
        return false;
      }
      bool run() {
        // The configuration, as WireGuardTestServer --print-config writes it, put where a browser would have saved it.
        String conf(*allocator), path(*allocator);
        if (!conf.assign("[Interface]\nPrivateKey = OD55f7cI4wOPGINy6cZny3eh2XiIb3P6xhskRXRfLFU=\nAddress = 10.66.0.2/32\n\n[Peer]\n"
                         "PublicKey = uvnl8CMKWpUklym1ObfBcOaXFUZ6D1ECQUA4o/UYu3w=\nAllowedIPs = 10.66.0.0/24\nPersistentKeepalive = 25\nEndpoint = ") ||
            !conf.append(TCOS_VPN_SELFTEST) || !conf.append("\n") || !path.assign(filesystem::layout::kDownloads) || !path.append("/vpn-selftest.conf"))
          return false;
        {
          UniquePointer<filesystem::IFile> file;
          uint64_t put = 0;
          if (files->open_file(path.view(), filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok ||
              file->write(0, text_as_bytes(conf.view()), &put) != filesystem::Status::Ok || put != conf.size()) {
            say("the configuration file could not be written");
            return false;
          }
          static_cast<void>(file->flush());
        }
        desktop::VpnConnections& window = shell->vpn_connections();
        if (!padlock(desktop::VpnTrayIcon::Look::Unlocked)) say("the padlock is not open before connecting");
        // Import..., then OK in the properties, then a new master password for the private key.
        bool imported = false;
        shell->window().locked([&] { imported = window.open() && window.import_file(path.view()) && window.profile_dialog().showing(); });
        if (!imported) {
          say("the configuration was not imported");
          return false;
        }
        uint32_t id = 0;
        for (uint32_t i = 0; i < 50 && !id; ++i) {
          shell->window().locked([&] {
            if (window.form().showing() && (window.form().row_count() == 1 || window.form().row_count() == 2)) {
              // a new vault (the password twice), or the one an earlier run left on the disk (unlock it)
              for (uint32_t row = 0; row < window.form().row_count(); ++row) window.form().box(row).set_text("selftest");
              window.form().ok_button().click();
            } else if (window.profile_dialog().showing()) {
              window.profile_dialog().ok_button().click();
            }
            if (!window.profile_dialog().showing() && window.profile_dialog().accepted()) id = window.profile_dialog().saved_id();
          });
          kernel::sleep_ms(100);
        }
        if (!id || !vpn->has_secret(id, network::vpn::secrets::kPrivateKey)) {
          say("the imported connection was not saved with its key");
          return false;
        }
        say("imported");
        // Connect (as the padlock's menu does); the network may still be coming up, so it is tried for a while.
        bool connected = false;
        for (uint32_t attempt = 0; attempt < 6 && !connected; ++attempt) {
          shell->window().locked([&] { static_cast<void>(window.connect_profile(id)); });
          connected = wait_state(network::vpn::VpnState::Connected, 20);
          if (!connected) {
            const network::vpn::VpnStatus status = vpn->status();
            console::puts("vpn-selftest: not yet connected: ");
            console::puts(StringView(status.error_text));
            console::puts("\n");
            vpn->disconnect();
            static_cast<void>(wait_state(network::vpn::VpnState::Disconnected, 10));
          }
        }
        if (!connected) {
          say("not connected");
          return false;
        }
        say("connected");
        const bool locked = padlock(desktop::VpnTrayIcon::Look::Locked);
        say(locked ? "padlock closed" : "padlock NOT closed");
        const bool through = echo();
        say(through ? "echo through the tunnel ok" : "echo through the tunnel FAILED");
        const network::vpn::VpnStatus status = vpn->status();
        const bool counted = status.statistics.bytes_sent > 0 && status.statistics.bytes_received > 0;
        shell->window().locked([&] { static_cast<void>(window.disconnect()); });
        const bool down = wait_state(network::vpn::VpnState::Disconnected, 20);
        const bool open = padlock(desktop::VpnTrayIcon::Look::Unlocked);
        say(down && open ? "disconnected, padlock open" : "disconnect FAILED");
        const network::IpAddress server(network::Ipv4Address::make(10, 66, 0, 1));
        const bool restored = stacks->route(server) == stacks->route_physical(server);
        if (!restored) say("traffic still goes to the tunnel after it closed");
        return locked && through && counted && down && open && restored;
      }
      static void main(void* argument) {
        VpnSelfTest& t = *static_cast<VpnSelfTest*>(argument);
        kernel::sleep_ms(3000);   // (the desktop comes up first)
        const bool passed = t.vpn && t.run();
        console::puts(passed ? "vpn-selftest: PASSED\n" : "vpn-selftest: FAILED\n");
        end_unattended_run(*t.shell, passed);
      }
    };
    static VpnSelfTest vpn_selftest{&shared_allocator, &explorer_files.file_system(), &desktop, desktop.vpn_connections().vpn(), &stacks};
    kernel::detach(kernel::spawn(&VpnSelfTest::main, &vpn_selftest, "vpn-selftest"));
#endif
#ifdef TCOS_FILETRANSFER_SELFTEST
    // The build asked for File Transfer's whole path to be tried (tests/filetransfer_qemu.sh): once the network is up, the window is opened and
    // told to connect to the server TCOS_FILETRANSFER_SELFTEST names (an address with user and password, e.g. sftp://alice:secret@10.0.2.2:2222/),
    // the server's identity is accepted as a user would (its fingerprint goes to the debug console, for the script to compare), a file made here is
    // uploaded and the server's hello.txt is downloaded - through the window's own commands, its engine's worker thread and the kernel's network.
    struct FileTransferSelfTest {
      allocators::IAllocator* allocator;
      filesystem::IFileSystem* files;
      desktop::Desktop* shell;
      enum : uint64_t { kUploadBytes = 3 * 1024 * 1024 + 123 };   // (a local class has no static members)
      const char* const kUploadName = "transfer-selftest.bin";

      static int32_t row_of(allocators::IAllocator& allocator, gui::ListView& list, StringView name) {
        String cell(allocator);
        for (uint32_t i = 0; i < list.item_count(); ++i)
          if (list.item_text(i, 0, &cell) && cell.view().equals(name)) return static_cast<int32_t>(i);
        return -1;
      }
      // Waits (at most `seconds`) for the queue to run empty; true if nothing failed.
      bool queue_done(desktop::TransferClient& client, uint32_t seconds) {
        for (uint32_t i = 0; i < seconds * 10; ++i) {
          kernel::sleep_ms(100);
          const desktop::TransferEngine::Totals totals = client.engine().totals();
          if (totals.waiting() == 0) return totals.failed + totals.cancelled == 0 && totals.done > 0;
        }
        return false;
      }
      // Chooses `name` on a side once it is listed, and runs `command` on it.
      bool transfer(desktop::TransferClient& client, desktop::TransferClient::PaneId side, StringView name) {
        for (uint32_t i = 0; i < 100; ++i) {
          uint32_t queued = 0;
          bool listed = false;
          shell->window().locked([&] {
            const int32_t row = row_of(*allocator, client.list(side), name);
            if (row < 0) return;
            listed = true;
            client.list(side).select_item(row);
            queued = client.queue_selection(side, true);
          });
          if (listed) return queued == 1 && queue_done(client, 120);
          if (i % 20 == 19) client.refresh(side);
          kernel::sleep_ms(100);
        }
        return false;
      }
      bool run() {
        desktop::Site site(*allocator);
        String password(*allocator), path(*allocator);
        if (!desktop::TransferSites::parse_address(TCOS_FILETRANSFER_SELFTEST, &site, &password)) {
          console::puts("filetransfer-selftest: the address is not one\n");
          return false;
        }
        // The file to upload: bytes the script can make again.
        if (!path.assign(filesystem::layout::kDesktop) || !path.append("/") || !path.append(kUploadName)) return false;
        {
          UniquePointer<filesystem::IFile> file;
          ByteBuffer block(*allocator);
          if (files->open_file(path.view(), filesystem::OpenMode::CreateTruncate, &file) != filesystem::Status::Ok || !block.append_unwritten(64 * 1024)) {
            console::puts("filetransfer-selftest: the file to upload could not be made\n");
            return false;
          }
          for (uint64_t offset = 0; offset < kUploadBytes;) {
            const uint64_t n = kUploadBytes - offset < block.size() ? kUploadBytes - offset : block.size();
            ArrayView<uint8_t> bytes = block.writable_view().first(n);
            for (uint64_t i = 0; i < n; ++i) bytes[i] = static_cast<uint8_t>((offset + i) * 31 + ((offset + i) >> 8) + 7);
            uint64_t put = 0;
            if (file->write(offset, ConstByteView(bytes.data(), n), &put) != filesystem::Status::Ok || put != n) return false;
            offset += n;
          }
          static_cast<void>(file->flush());
        }
        desktop::TransferClient* client = nullptr;
        bool connected = false;
        for (uint32_t attempt = 0; attempt < 30 && !connected; ++attempt) {   // (DHCP may take a while)
          kernel::sleep_ms(2000);
          if (!client) client = shell->open_transfer_client();
          if (!client) continue;
          client->set_if_exists(desktop::TransferEngine::IfExists::Overwrite);   // (the disk may hold the files of an earlier run)
          shell->window().locked([&] {
            if (shell->notice_dialog().showing()) shell->notice_dialog().close();   // (the last attempt's failure)
            if (client->session() == desktop::TransferClient::Session::Disconnected) static_cast<void>(client->connect(site, password.view()));
          });
          for (uint32_t i = 0; i < 300 && !connected; ++i) {
            kernel::sleep_ms(100);
            bool over = false;
            shell->window().locked([&] {
              if (client->identity_dialog().showing()) {
                console::puts("filetransfer-selftest: identity ");
                console::puts(client->identity_dialog().fingerprint_label().text());
                console::puts("\n");
                client->identity_dialog().trust_button().click();
              }
              connected = client->session() == desktop::TransferClient::Session::Connected;
              over = client->session() == desktop::TransferClient::Session::Disconnected;
            });
            if (over) break;
          }
        }
        console::puts(connected ? "filetransfer-selftest: connected\n" : "filetransfer-selftest: not connected\n");
        if (!connected) return false;
        const bool up = transfer(*client, desktop::TransferClient::kLocal, kUploadName);
        console::puts(up ? "filetransfer-selftest: upload ok\n" : "filetransfer-selftest: upload FAILED\n");
        const bool down = transfer(*client, desktop::TransferClient::kRemote, "hello.txt");
        console::puts(down ? "filetransfer-selftest: download ok\n" : "filetransfer-selftest: download FAILED\n");
        // What arrived here.
        bool same = false;
        UniquePointer<filesystem::IFile> file;
        ByteBuffer text(*allocator);
        uint64_t got = 0;
        if (down && path.assign(filesystem::layout::kDesktop) && path.append("/hello.txt") && files->open_file(path.view(), filesystem::OpenMode::Read, &file) == filesystem::Status::Ok &&
            file->size() > 0 && file->size() < 200 && text.append_unwritten(file->size()) && file->read(0, text.writable_view(), &got) == filesystem::Status::Ok && got == text.size()) {
          console::puts("filetransfer-selftest: downloaded: ");
          console::puts(StringView(reinterpret_cast<const char*>(text.view().data()), text.size()).trimmed());   // (bytes of a text file, shown as they are)
          console::puts("\n");
          same = true;
        }
        client->disconnect();
        return up && down && same;
      }
      static void main(void* argument) {
        FileTransferSelfTest& t = *static_cast<FileTransferSelfTest*>(argument);
        const bool passed = t.run();
        console::puts(passed ? "filetransfer-selftest: PASSED\n" : "filetransfer-selftest: FAILED\n");
        end_unattended_run(*t.shell, passed);
      }
    };
    static FileTransferSelfTest filetransfer_selftest{&shared_allocator, &explorer_files.file_system(), &desktop};
    kernel::detach(kernel::spawn(&FileTransferSelfTest::main, &filetransfer_selftest, "filetransfer-selftest"));
#endif
#ifdef TCOS_WINGET_SELFTEST
    // The build asked for the App Manager's Windows side to be tried (tests/winget_qemu.sh): once the network is up, winget's index is fetched and read, the
    // package is installed (a setup program is run in the Windows layer), what the Start menu then lists is said, and the package is removed again.
    struct WingetSelfTest {
      allocators::IAllocator* allocator;
      filesystem::IFileSystem* files;
      desktop::appman::HttpNetwork* network;
      desktop::appman::ISetupHost* setup;
      desktop::Desktop* shell;      // (shut down when an unattended run ends: end_unattended_run)
      static void main(void* argument) {
        WingetSelfTest& t = *static_cast<WingetSelfTest*>(argument);
        desktop::appman::WingetCatalog catalog(*t.allocator);
        bool fetched = false;
        for (uint32_t attempt = 0; attempt < 30 && !fetched; ++attempt) {      // (DHCP may take a while)
          kernel::sleep_ms(2000);
          String index(*t.allocator);
          fetched = t.network->fetch(desktop::appman::kWingetIndexUrl, desktop::appman::kMaxWingetIndexBytes, &index) && catalog.parse_index(index.view().bytes());
        }
        console::puts("winget-selftest: index ");
        console::puts(fetched ? "ok, " : "FAILED, ");
        console::put_dec(static_cast<int64_t>(catalog.count()));
        console::puts(" packages (");
        console::puts(t.network->last_error());
        console::puts(")\n");
        const desktop::appman::WingetPackage* package = catalog.find(TCOS_WINGET_SELFTEST);
        desktop::appman::WingetInstaller installer(*t.allocator, *t.files, *t.network, t.setup);
        desktop::appman::Progress progress;
        progress.changed = [](void*, const desktop::appman::Progress& p) {
          if (p.running_setup) console::puts("winget-selftest: running the setup program\n");
        };
        String detail(*t.allocator);
        // While a setup program runs: what its threads are doing, every 30 seconds (a program that waits for something that never comes shows here).
        static bool installing = false;
        installing = true;
        kernel::detach(kernel::spawn([](void*) {
          for (uint32_t s = 1; __atomic_load_n(&installing, __ATOMIC_RELAXED); ++s) {
            kernel::sleep_ms(1000);
            if (__atomic_load_n(&installing, __ATOMIC_RELAXED) && s % 30 == 0) kernel::usermode::report();
          }
        }, nullptr, "winget-report"));
        desktop::appman::Result r = package ? installer.install(*package, &progress, &detail) : desktop::appman::Result::NoManifest;
        if (r == desktop::appman::Result::BadChecksum) {   // (as a user answering "Install Anyway": winget's manifest often lags the vendor's file)
          console::puts("winget-selftest: checksum differs from the manifest; installing anyway\n");
          r = installer.install(*package, &progress, &detail, true);
        }
        __atomic_store_n(&installing, false, __ATOMIC_RELAXED);
        console::puts("winget-selftest: install " TCOS_WINGET_SELFTEST ": ");
        console::puts(desktop::appman::result_name(r));
        console::puts(" (");
        console::puts(detail.view());
        console::puts("; ");
        console::puts(t.network->last_error());
        console::puts("), ");
        console::put_dec(static_cast<int64_t>(progress.done));
        console::puts(" bytes\n");
        List<desktop::InstalledApp> apps(*t.allocator);
        if (desktop::find_installed_apps(*t.files, *t.allocator, &apps))
          for (const desktop::InstalledApp& app : apps.view()) {
            console::puts("winget-selftest: start menu: ");
            console::puts(app.label.view());
            console::puts(" -> ");
            console::puts(app.program.view());
            console::puts("\n");
          }
#ifdef TCOS_WINGET_SELFTEST_RUN
        // The build asked for the installed programs to be started too (tests/winget_qemu.sh with RUN=1): each one runs for up to a minute.
        if (r == desktop::appman::Result::Ok && t.setup)
          for (const desktop::InstalledApp& app : apps.view()) {
            if (app.platform != desktop::AppPlatform::Windows) continue;
            static bool stop_program = false;
            __atomic_store_n(&stop_program, false, __ATOMIC_RELAXED);
            kernel::detach(kernel::spawn([](void*) {
              kernel::sleep_ms(60000);
              __atomic_store_n(&stop_program, true, __ATOMIC_RELAXED);
            }, nullptr, "winget-run-timer"));
            uint32_t exit_code = 0;
            String message(*t.allocator);
            StringView words[16];
            uint64_t count = 0;
            for (StringView rest(TCOS_WINGET_SELFTEST_RUN_ARGUMENTS); !rest.empty() && count < 16;) {
              StringView word, after;
              if (!rest.split_once('|', &word, &after)) { word = rest; after = StringView(); }
              if (!word.empty()) words[count++] = word;
              rest = after;
            }
            List<String> own(*t.allocator);      // (no arguments asked for: the entry's own, as the Start menu starts it - cmd.exe /c <file> for a batch file)
            if (count == 0 && desktop::installed_app_arguments(app, &own))
              for (const String& word : own.view()) if (count < 16) words[count++] = word.view();
            console::puts("winget-selftest: starting ");
            console::puts(app.label.view());
            console::puts(": ");
            console::puts(app.program.view());
            for (uint64_t w = 0; w < count; ++w) { console::puts(" ["); console::puts(words[w]); console::puts("]"); }
            console::puts("\n");
            const bool ran = t.setup->run(app.program.view(), ArrayView<const StringView>(words, count), &stop_program, &exit_code, &message);
            console::puts("winget-selftest: run ");
            console::puts(app.program.view());
            console::puts(": ");
            if (ran) {
              console::puts("exit code ");
              console::put_hex(exit_code);
            } else {
              console::puts("not run or stopped (");
              console::puts(message.view());
              console::puts(")");
            }
            console::puts("\n");
          }
#endif
#ifdef TCOS_WINGET_SELFTEST_KEEP
        constexpr bool keep = true;
#else
        constexpr bool keep = false;
#endif
        if (keep && r == desktop::appman::Result::Ok) {
          console::puts("winget-selftest: the package stays installed (TCOS_WINGET_SELFTEST_KEEP)\n");
          (void)t.files->flush();
        }
        if (!keep && r == desktop::appman::Result::Ok) {
          const desktop::appman::Result removed = installer.remove(package->id.view(), &detail);
          console::puts("winget-selftest: remove: ");
          console::puts(desktop::appman::result_name(removed));
          console::puts(" (");
          console::puts(detail.view());
          console::puts(")\n");
          apps.clear();
          uint64_t left = 0;
          if (desktop::find_installed_apps(*t.files, *t.allocator, &apps))
            for (const desktop::InstalledApp& app : apps.view()) left += app.platform == desktop::AppPlatform::Windows;
          console::puts("winget-selftest: Windows programs in the start menu after the removal: ");
          console::put_dec(static_cast<int64_t>(left));
          console::puts(installer.installed(package->id.view()) ? ", still on record\n" : ", no longer on record\n");
        }
        console::puts(r == desktop::appman::Result::Ok ? "winget-selftest: PASSED\n" : "winget-selftest: FAILED\n");
        end_unattended_run(*t.shell, r == desktop::appman::Result::Ok);
      }
    };
    static WingetSelfTest winget_selftest{&shared_allocator, &explorer_files.file_system(), &appman_network, &appman_setup, &desktop};
    kernel::detach(kernel::spawn(&WingetSelfTest::main, &winget_selftest, "winget-selftest"));
#endif
    explorer_files.set_notifier(on_storage_change, &desktop);
    EjectContext eject_context{&explorer_files, {}};
    desktop.explorer().set_eject_handler(on_eject, &eject_context);
    if (!explorer_files.start_service()) Entry(Level::Warning, "Storage").text("could not start hot-plug polling; USB sticks plugged in later are not seen");
    SystemMonitor monitor(allocator);
    monitor.set_gpu(gpu);
    if (system_npu.hardware_present()) {   // (the software NPU is the CPU: it has no meter of its own)
      hardware::INeuralProcessingUnit& npu_now = system_npu.npu();   // (the Intel accelerator, when its firmware runs, replaced the one taken at the start)
      npu_now.set_clock(&clock);
      monitor.set_npu(&npu_now);
    }
    monitor.set_pci(&pci);
    // The battery: only a machine whose ACPI tables describe one runs any AML (a laptop; a desktop or a virtual machine has none).
    hardware::SystemAcpiHost acpi_host(&pci, paging_ok ? &mmio : nullptr);
    hardware::AcpiBattery battery(acpi_host, shared_allocator);
    hardware::AcpiTables acpi_tables(st);
    if (acpi_tables.initialize()) {
      const bool has_battery = battery.initialize(acpi_tables);
      Entry e(battery.tables_faulty() ? Level::Warning : Level::Info, "ACPI");
      e.dec(battery.object_count()).text(" objects from ").dec(battery.tables_loaded()).text(" table(s)");
      if (battery.tables_faulty()) e.text("; ").dec(battery.tables_faulty()).text(" stopped at a fault (").text(battery.last_load_error()).text(")");
      if (has_battery) {
        monitor.set_battery(&battery);
        const hardware::BatteryStatus first = battery.read();
        Entry e2(Level::Ok, "Battery");
        e2.dec(battery.battery_count()).text(" battery device(s)");
        if (!first.present) e2.text(", none inserted");
        else if (first.percent < 0) e2.text(", charge unknown");
        else e2.text(", ").dec(static_cast<uint32_t>(first.percent)).text("%").text(first.state == hardware::BatteryState::Charging ? ", charging" : first.state == hardware::BatteryState::Discharging ? ", discharging" : first.state == hardware::BatteryState::Full ? ", full" : "");
      }
    }
    // The Chrome EC of a Framework laptop or a Chromebook (docs/FrameworkLaptop.md): only when the ACPI tables name it or its memory map signature reads
    // back. Its sensors and fans join the hardware monitor; the battery charge limit kept in the system settings is given to it again.
    hardware::SystemChromeEc chrome_ec;
    hardware::SettingsChargeLimitStore charge_limit_store(settings);
    if (chrome_ec.probe(battery.object_count() ? &battery.interpreter() : nullptr)) {
      hardware::ChromeEcStack& ec_stack = chrome_ec.stack();
      Entry e(Level::Ok, "EC");
      e.text("Chrome EC ").text(ec_stack.ec()->version().read_write.c_str()).text(ec_stack.ec()->transport_kind() == hardware::EcTransportKind::Mec ? " (Microchip EMI" : " (LPC");
      e.text(chrome_ec.found_in_acpi() ? ", ACPI)" : ", memory map signature)");
      if (hardware::ChromeEcHardwareMonitor* sensors = ec_stack.monitor())
        e.text(", ").dec(sensors->channel_count(hardware::MonitorChannel::Temperature)).text(" sensors, ").dec(sensors->channel_count(hardware::MonitorChannel::Fan)).text(" fan(s)");
      if (ec_stack.keyboard_backlight()) e.text(", keyboard backlight");
      if (ec_stack.restore_charge_limit(charge_limit_store)) Entry(Level::Info, "EC").text("battery charge limit restored");
      if (const Optional<hardware::FrameworkChargeLimit> limit = ec_stack.charge_limit()) Entry(Level::Info, "EC").text("battery charge limit ").dec(limit->max_percent).text("%");
      if (const Optional<hardware::FrameworkPrivacySwitches> privacy = ec_stack.privacy_switches())
        Entry(Level::Info, "EC").text("privacy switches: camera ").text(privacy->camera_connected ? "on" : "off").text(", microphone ").text(privacy->microphone_connected ? "on" : "off");
    } else if (chrome_ec.found_in_acpi()) {
      Entry(Level::Warning, "EC").text("the ACPI tables name a Chrome EC but it did not answer: ").text(chrome_ec.problem());
    }
#ifdef TCOS_ACPI_EVENTS
    // The ACPI events: the general purpose events and the fixed buttons are read by the loop (and when the SCI arrives, at once), the embedded controller's events are asked for, and the
    // buttons of the laptop (power, sleep, lid) are reported. With the Thunderbolt controller its _PRW wake event is armed too: the firmware's method for the event says Notify(device, 2).
    hardware::SystemAcpiPorts acpi_ports(paging_ok ? &register_mapper : nullptr);
    UniquePointer<hardware::AcpiEvents> acpi_events;
    AcpiButtonSink acpi_buttons;
    AcpiSciState acpi_sci;
    UniquePointer<hardware::MmioIoApicWindow> acpi_ioapic_window;
    UniquePointer<hardware::IoApic> acpi_ioapic;
    bool acpi_sci_working = false;
    int32_t acpi_sci_device = -1;                                   // (kernel::register_io_device)
    if (acpi_tables.initialize()) {
      acpi_events = UniquePointer<hardware::AcpiEvents>::make(shared_allocator, acpi_host, acpi_ports, shared_allocator);
      if (acpi_events && acpi_events->initialize(acpi_tables) && acpi_events->enable_acpi_mode()) {
        acpi_events->set_button_listener(&acpi_buttons);
        const bool has_ec = acpi_events->enable_embedded_controller();
        chrome_ec.add_interpreter(acpi_events->interpreter());   // (its _Qxx methods may send Chrome EC host commands too)
        const uint32_t buttons = acpi_events->enable_buttons();
        Entry(Level::Info, "ACPI").text("events: ").text(has_ec ? "embedded controller armed, " : "no embedded controller events, ").dec(buttons).text(" button source(s)");
        bool lid = false;
        if (acpi_events->lid_open(&lid)) Entry(Level::Info, "ACPI").text(lid ? "lid is open" : "lid is closed");
        // the SCI: the I/O APIC input the MADT names, the vector kVectorAcpiSci to this core
        const uint32_t apic_id = kernel::running() ? kernel::apic::this_apic_id() : 0xFFFF;
        const ConstByteView madt = acpi_tables.find("APIC");
        hardware::IoApicInfo ioapics[8];
        const uint32_t ioapic_count = hardware::madt_ioapics(madt, ArrayView<hardware::IoApicInfo>(ioapics, 8));
        const hardware::SciRoute route = hardware::madt_sci_route(madt, acpi_events->fadt().sci_interrupt);
        if (paging_ok && apic_id <= 0xFF && ioapic_count != 0 && acpi_events->fadt().sci_interrupt != 0) {
          for (uint32_t i = 0; i < ioapic_count && i < 8 && !acpi_sci_working; ++i) {
            hardware::MmioRegion region;
            if (!register_mapper.map_registers(ioapics[i].address, 0x20, &region)) continue;
            acpi_ioapic_window = UniquePointer<hardware::MmioIoApicWindow>::make(shared_allocator, region);
            if (!acpi_ioapic_window) break;
            acpi_ioapic = UniquePointer<hardware::IoApic>::make(shared_allocator, *acpi_ioapic_window, ioapics[i].gsi_base);
            if (acpi_ioapic && acpi_ioapic->contains(route.gsi)) {
              acpi_sci.ioapic = acpi_ioapic.get();
              acpi_sci.gsi = route.gsi;
              acpi_sci_device = kernel::register_io_device("acpi-sci", static_cast<int32_t>(kernel::current_core()));
              kernel::set_device_interrupt_handler(kernel::kVectorAcpiSci, acpi_sci_device, &on_acpi_sci, &acpi_sci);
              acpi_sci_working = acpi_ioapic->route(route.gsi, kernel::kVectorAcpiSci, apic_id, route.level, route.active_low, false);
              if (!acpi_sci_working) {
                kernel::set_device_interrupt_handler(kernel::kVectorAcpiSci, acpi_sci_device, nullptr, nullptr);
                kernel::unregister_io_device(acpi_sci_device);
                acpi_sci_device = -1;
              }
            }
            if (!acpi_sci_working) {
              acpi_ioapic = UniquePointer<hardware::IoApic>();
              acpi_ioapic_window = UniquePointer<hardware::MmioIoApicWindow>();
            }
          }
        }
        Entry(acpi_sci_working ? Level::Ok : Level::Info, "ACPI").text(acpi_sci_working ? "SCI: GSI " : "SCI not routed (events are polled); GSI ").dec(route.gsi).text(route.level ? ", level" : ", edge").text(route.active_low ? ", active low" : ", active high");
      } else {
        acpi_events = UniquePointer<hardware::AcpiEvents>();
      }
    }
#endif
#ifdef TCOS_THUNDERBOLT
    ThunderboltWakeListener thunderbolt_wake;
    auto arm_thunderbolt_wake = [&](ThunderboltController& tb) {      // (once the controller is up)
      if (!acpi_events) return;
      acpi::Node* controller = acpi_events->find_pci_device(pci, tb.address);
      uint32_t thunderbolt_node = 0;
      if (tb.io_device >= 0 && controller && acpi_events->proximity_domain(controller, &thunderbolt_node))   // (its node, for where its interrupt may go)
        kernel::set_io_device_node(tb.io_device, thunderbolt_node);
      thunderbolt_wake.events = acpi_events.get();
      tb.wake = &thunderbolt_wake.sources[&tb - thunderbolt_controllers];
      tb.wake->controller = controller;
      acpi_events->set_listener(&thunderbolt_wake);
      hardware::AcpiEvents::WakeSource source;
      const bool armed = controller && acpi_events->wake_source(controller, &source) && acpi_events->enable_wake(controller);
      Entry e(armed ? Level::Ok : Level::Info, "Thunderbolt");
      if (armed)
        thunderbolt_entry(e, tb).text("wake: ACPI event ").dec(source.gpe).text(" armed (from sleep state S").dec(source.deepest_state).text(")");
      else
        thunderbolt_entry(e, tb).text(controller ? "the controller names no wake event in the ACPI tables" : "the controller is not described in the ACPI tables");
    };
#endif
    // The screen's brightness (the Fn keys and the firmware's brightness notifications): the panel's ACPI methods if the tables have them, else the PWM of the PCH as the firmware left it.
    hardware::AcpiBacklight* acpi_backlight_ptr = nullptr;
    UniquePointer<hardware::AcpiBacklight> acpi_backlight;
    UniquePointer<hardware::AcpiVideoKeys> acpi_video_keys;
    UniquePointer<hardware::IntelPchBacklight> pch_backlight;
#ifdef TCOS_ACPI_EVENTS
    // The laptop makers' hotkeys (Dell, HP, Lenovo, ASUS and Intel's HID event filter and virtual buttons): their keys become a keyboard of
    // the system's, so they reach the desktop and programs as a USB keyboard's would; the power and sleep keys count as the ACPI buttons, and
    // the microphone mute key mutes the recording side.
    struct LaptopHotkeyTargets {
      hardware::LaptopKeyboard keyboard;
      AcpiButtonSink* buttons = nullptr;
      audio::AudioCaptureHub* capture = nullptr;
    };
    LaptopHotkeyTargets laptop_targets;
    laptop_targets.buttons = &acpi_buttons;
    laptop_targets.capture = capture_hub.get();
    struct LaptopKeyboardMembership {   // (taken out of the merged keyboard again before it goes away)
      hardware::CompositeKeyboard& keyboards;
      hardware::LaptopKeyboard* joined = nullptr;
      ~LaptopKeyboardMembership() {
        if (!joined) return;
        joined->release_all();
        (void)keyboards.remove(joined);
      }
    } laptop_keyboard_membership{input.keyboards()};
    UniquePointer<hardware::LaptopHotkeys> laptop_hotkeys;
    UniquePointer<hardware::LaptopChargeLimit> laptop_charge_limit;
#endif
#ifdef TCOS_ACPI_EVENTS
    if (acpi_events) {
      acpi::Node* panels[4];
      const uint32_t found = hardware::AcpiBacklight::find_devices(acpi_events->interpreter(), panels, 4);
      for (uint32_t i = 0; i < found && !acpi_backlight; ++i) {
        auto candidate = UniquePointer<hardware::AcpiBacklight>::make(shared_allocator, acpi_events->interpreter(), panels[i]);
        if (candidate && candidate->initialize()) acpi_backlight = static_cast<UniquePointer<hardware::AcpiBacklight>&&>(candidate);
      }
      if (acpi_backlight) {
        acpi_backlight_ptr = acpi_backlight.get();
        desktop.set_backlight(acpi_backlight.get());
        acpi_video_keys = UniquePointer<hardware::AcpiVideoKeys>::make(shared_allocator, *acpi_backlight,
            [](void* d, bool brighter) { static_cast<desktop::Desktop*>(d)->adjust_brightness(brighter ? 10 : -10); }, &desktop);
        if (acpi_video_keys) acpi_events->add_listener(acpi_video_keys.get());
        Entry(Level::Ok, "Display").text("backlight: ACPI, ").dec(acpi_backlight->steps()).text(" levels");
      }
      laptop_hotkeys = UniquePointer<hardware::LaptopHotkeys>::make(shared_allocator, acpi_events->interpreter(),
          [](void* c, uint8_t key, bool pressed) {
            LaptopHotkeyTargets* t = static_cast<LaptopHotkeyTargets*>(c);
            switch (key) {
              case hardware::platform_key::kPower: if (pressed) t->buttons->on_button(hardware::AcpiButton::Power, false); return;
              case hardware::platform_key::kSleep: if (pressed) t->buttons->on_button(hardware::AcpiButton::Sleep, false); return;
              case hardware::platform_key::kMicMute: if (pressed && t->capture) t->capture->set_master_muted(!t->capture->master_muted()); return;
              default: (void)t->keyboard.post(key, pressed); return;
            }
          },
          &laptop_targets, !acpi_backlight_ptr, [](uint32_t us) { kernel::sleep_us(us); });
      if (laptop_hotkeys && laptop_hotkeys->initialize() != 0 && acpi_events->add_listener(laptop_hotkeys.get())) {
        if (input.keyboards().add(&laptop_targets.keyboard)) laptop_keyboard_membership.joined = &laptop_targets.keyboard;
        Entry e(Level::Ok, "Keyboard");
        e.text("laptop hotkeys:");
        for (uint32_t bit = 0; bit < hardware::LaptopHotkeys::kDriverCount; ++bit)
          if (laptop_hotkeys->drivers() & (1u << bit)) e.text(" ").text(hardware::LaptopHotkeys::driver_name(static_cast<hardware::LaptopHotkeys::Driver>(1u << bit)));
      } else {
        laptop_hotkeys = UniquePointer<hardware::LaptopHotkeys>();
      }
      // The battery charge limit of a ThinkPad, an IdeaPad / Yoga / Legion or an ASUS laptop: the one kept in the system settings (the same as
      // the Framework EC's) is given to the firmware again, which may have forgotten it on a power cycle.
      laptop_charge_limit = UniquePointer<hardware::LaptopChargeLimit>::make(shared_allocator, acpi_events->interpreter(), [](uint32_t ms) { kernel::sleep_ms(ms); });
      if (hardware::ILaptopChargeLimit* limit = laptop_charge_limit ? laptop_charge_limit->initialize() : nullptr) {
        Entry e(Level::Ok, "Battery");
        e.text("charge limit: ").text(limit->name());
        if (const Optional<uint8_t> saved = charge_limit_store.load()) {
          if (limit->set_limit(*saved)) e.text(", restored ").dec(*saved).text("%");
          else e.text(", the saved ").dec(*saved).text("% was refused");
        }
        if (const Optional<hardware::ChargeLimitState> now = limit->state()) {
          if (!now->limited) e.text(", off");
          else if (now->stop_percent) e.text(", stops at ").dec(*now->stop_percent).text("%");
          else e.text(", on (the firmware's level)");
        }
      } else {
        laptop_charge_limit = UniquePointer<hardware::LaptopChargeLimit>();
      }
    }
#endif
    // The driver units' second half: firmware files are readable now, so the adapters whose unit could not start without them are offered again, and
    // the devices ACPI describes (no PCI function: a SoC's GPU, NPU or codec) get their units. Everything a unit was lent here ends with this scope.
    hardware::driver::SystemFirmwareSource driver_firmware_files(explorer_files.file_system(), shared_allocator);
    hardware::driver::AcpiPlatformBus driver_platform_bus(shared_allocator);
    struct DriverUnitsScope {
      hardware::driver::DriverHost* host;
      hardware::GpuPool& pool;
      DriverFirmware& firmware;
      ~DriverUnitsScope() {
        pool.drop_unit_drivers();
        if (host) host->stop_all();
        firmware.files = nullptr;
      }
    } driver_units_scope{driver_host, gpu_pool, driver_firmware};
    driver_firmware.files = &driver_firmware_files;
    {
      hardware::driver::DriverHost::Started driver_units_started;
      if (driver_host) {
        (void)gpu_pool.bind_unit_drivers();
#ifdef TCOS_ACPI_EVENTS
        if (acpi_events && driver_registry.count() != 0 && driver_platform_bus.build(acpi_events->interpreter())) driver_units_started = driver_host->start_platform_devices(driver_platform_bus);
#endif
      }
      Entry(Level::Info, "Driver units").dec(driver_registry.count()).text(" registered, ").dec(driver_units_started.matched).text(" platform devices matched, ")
          .dec(driver_host ? driver_host->count() : 0).text(" started");
      for (uint32_t i = 0; driver_host && i < driver_host->count(); ++i) {
        if (hardware::driver::IDriverInstance* instance = driver_host->instance(i)) Entry(Level::Info, "Driver unit").text(instance->name()).text(": ").text(instance->status());
      }
      // An NPU a unit drives becomes the system's NPU, unless a vendor device (Intel, AMD) was started above; the CPU's unit stays behind it for what it
      // does not do. (What took a pointer to the NPU before this point keeps the CPU's unit, which stays valid.)
      if (hardware::INeuralProcessingUnit* unit_npu = driver_host ? driver_host->neural_processing_unit() : nullptr) {
        const bool taken = system_npu.set_unit_device(unit_npu);
        Entry(Level::Info, "Driver unit").text("NPU offered: ").text(unit_npu->name()).text(taken ? " (now the system NPU)" : " (a vendor NPU device keeps the work)");
      }
    }
#ifdef TCOS_ACPI_EVENTS
    // The platform's way of cutting a sleeping discrete GPU's power (vga_switcheroo's handlers): Apple's gmux, NVIDIA's Optimus / JT / hybrid
    // _DSM, AMD's ATPX, or the ACPI power resources of the GPU or its root port. The GpuManager uses it once the GPU has been idle and nothing
    // on it would lose state (a GPU with only a probe, whose audio function no driver holds).
    hardware::X86GmuxPorts gmux_ports;
    UniquePointer<hardware::AppleGmux> gmux;
    UniquePointer<hardware::IGpuPlatformPower> gpu_platform_power[hardware::GpuTopology::kMaxAdapters];
    // The display mux (vga_switcheroo's switch): found and kept here, switched only on request (Display Settings' Graphics group, through
    // GpuMuxDesktop, which moves the panel's monitor along; GpuMuxSwitch::published() for others). The integrated GPU's side is the Intel driver's
    // eDP panel where native mode setting runs (it can light the panel again), else the firmware's framebuffer: the panel can go to the discrete
    // GPU, not come back.
    UniquePointer<hardware::IGpuMux> gpu_acpi_mux;
    hardware::GpuManagerLeases gpu_mux_leases(gpu_pool.manager());
    hardware::GopPanelOutput integrated_panel;
    UniquePointer<hardware::GpuMuxSwitch> gpu_mux_switch;
    UniquePointer<hardware::GpuMuxDesktop> gpu_mux_desktop;
    if (acpi_events && gpu_pool.manager().is_hybrid()) {
      acpi::AmlInterpreter& aml = acpi_events->interpreter();
      if (acpi::Node* gmux_device = hardware::AppleGmux::find_device(aml)) {
        hardware::AppleGmuxResource resource;
        if (hardware::AppleGmux::find_resource(aml, gmux_device, &resource) && resource.has_io) {
          gmux = UniquePointer<hardware::AppleGmux>::make(shared_allocator, gmux_ports, resource.io_base, resource.io_length, [](uint32_t us) { kernel::sleep_us(us); });
          if (gmux && !gmux->initialize()) gmux = UniquePointer<hardware::AppleGmux>();
        }
      }
      const hardware::GpuTopology& topology = gpu_pool.manager().topology();
      const int32_t integrated = topology.find_first(hardware::GpuKind::Integrated);
      for (uint32_t i = 0; i < gpu_pool.count(); ++i) {
        const hardware::GpuAdapter& a = topology.adapter(i);
        if (a.kind != hardware::GpuKind::Discrete || static_cast<int32_t>(i) == gpu_pool.manager().display_index()) continue;
        hardware::IGpuPlatformPower* power = nullptr;
        if (gmux) {
          power = gmux.get();
        } else {
          hardware::PciAddress bridge;
          const Optional<hardware::PciAddress> bridge_hint = hardware::pci_find_upstream_bridge(pci, a.device.address, &bridge) ? Optional<hardware::PciAddress>(bridge) : Optional<hardware::PciAddress>();
          const Optional<hardware::PciAddress> igpu = integrated >= 0 ? Optional<hardware::PciAddress>(topology.adapter(static_cast<uint32_t>(integrated)).device.address) : Optional<hardware::PciAddress>();
          gpu_platform_power[i] = hardware::GpuAcpiPower::find(aml, a.device.address, bridge_hint, a.device.vendor_id, shared_allocator, igpu, [](uint32_t ms) { kernel::sleep_ms(ms); });
          power = gpu_platform_power[i].get();
        }
        if (!power || !gpu_pool.manager().attach_platform_power(i, power)) continue;
        Entry(Level::Info, "GPU").text(gpu_pool.node(i)->probe ? gpu_pool.node(i)->probe->name() : a.name).text(": power cut while idle through ")
            .text(hardware::gpu_power_mechanism_name(power->mechanism()));
      }
      if (gmux) Entry(Level::Info, "GPU").text("Apple gmux ").dec(gmux->version_major()).text(".").dec(gmux->version_minor()).text(" (display switch)");
      int32_t mux_discrete = -1;
      for (uint32_t i = 0; i < gpu_pool.count() && mux_discrete < 0; ++i)
        if (topology.adapter(i).kind == hardware::GpuKind::Discrete && static_cast<int32_t>(i) != gpu_pool.manager().display_index()) mux_discrete = static_cast<int32_t>(i);
      const char* mux_kind = gmux ? "Apple gmux" : nullptr;
      if (!gmux && mux_discrete >= 0) {
        const hardware::GpuAdapter& a = topology.adapter(static_cast<uint32_t>(mux_discrete));
        hardware::PciAddress bridge;
        const Optional<hardware::PciAddress> bridge_hint = hardware::pci_find_upstream_bridge(pci, a.device.address, &bridge) ? Optional<hardware::PciAddress>(bridge) : Optional<hardware::PciAddress>();
        const Optional<hardware::PciAddress> igpu = integrated >= 0 ? Optional<hardware::PciAddress>(topology.adapter(static_cast<uint32_t>(integrated)).device.address) : Optional<hardware::PciAddress>();
        gpu_acpi_mux = hardware::GpuAcpiPower::find_mux(aml, a.device.address, bridge_hint, a.device.vendor_id, shared_allocator, igpu, [](uint32_t ms) { kernel::sleep_ms(ms); });
        if (gpu_acpi_mux) mux_kind = a.device.vendor_id == hardware::GpuAcpiPower::kVendorAmd ? "AMD ATPX" : "NVIDIA hybrid _DSM";
      }
      hardware::IGpuMux* mux = gmux ? static_cast<hardware::IGpuMux*>(gmux.get()) : gpu_acpi_mux.get();
      if (mux && mux_discrete >= 0 && integrated >= 0) {
        const bool on_integrated = gpu_pool.manager().display_index() == integrated;
        gpu_mux_switch = UniquePointer<hardware::GpuMuxSwitch>::make(shared_allocator, *mux, &gpu_mux_leases, integrated, mux_discrete,
                                                                     on_integrated ? hardware::GpuMuxTarget::Integrated : hardware::GpuMuxTarget::Discrete);
        if (gpu_mux_switch) {
          hardware::IPanelOutput* integrated_output = &integrated_panel;
          if (hardware::IntelGpu* intel = on_integrated ? system_gpu.intel_gpu() : nullptr; intel && intel->panel_output()) {
            intel->set_panel_delay([](uint32_t us) { kernel::sleep_us(us); });
            integrated_output = intel->panel_output();      // (native mode setting: the eDP panel can be lit again)
          }
          if (on_integrated) gpu_mux_switch->attach_output(hardware::GpuMuxTarget::Integrated, integrated_output);
          hardware::IPanelOutput* discrete_panel = gpu_pool.node(static_cast<uint32_t>(mux_discrete))->panel;
          gpu_mux_switch->attach_output(hardware::GpuMuxTarget::Discrete, discrete_panel);
          hardware::GpuMuxSwitch::publish(gpu_mux_switch.get());
          gpu_mux_desktop = UniquePointer<hardware::GpuMuxDesktop>::make(shared_allocator, *gpu_mux_switch, monitors, on_integrated ? gpu : nullptr,
                                                                        gpu_pool.node(static_cast<uint32_t>(mux_discrete))->gpu);
          desktop.set_graphics_switch(gpu_mux_desktop.get());
          if (integrated_output != &integrated_panel) Entry(Level::Info, "GPU").text("display switch: the integrated GPU drives the built-in panel natively (it can take it back)");
          const char* why = "";
          const bool can = gpu_mux_switch->can_switch_to(hardware::GpuMuxTarget::Discrete, &why);
          Entry(Level::Info, "GPU").text("display switch: ").text(mux_kind).text(", the panel on the ")
              .text(hardware::gpu_mux_target_name(on_integrated ? hardware::GpuMuxTarget::Integrated : hardware::GpuMuxTarget::Discrete))
              .text(can ? "; the discrete GPU can take it" : "; switching not possible: ").text(can ? "" : why);
        }
      }
    }
#endif
    // --- GPU hot plug (Multi/GpuHotplug): monitors plugged into a sleeping discrete GPU, whose own hot-plug detection is dark. The firmware's
    // notifications on the GPU, its outputs, its root port (their _PRW wake event armed) or the integrated GPU's ACPI video are checked from the
    // loop (a lease wakes the GPU, its probe reads the connectors); polling is available but off (GpuOutputPollPolicy). A change has the GPU's
    // HD audio read its pins and ELD again, and the desktop look for monitors.
    hardware::GpuHotplug gpu_hotplug(gpu_pool);
    struct GpuOutputSink final : hardware::IGpuOutputListener {
      hardware::GpuPool* pool = nullptr;
      hardware::SystemAudioDevices* audio = nullptr;
      uint32_t changed = 0;   // a bit per GPU, taken by the loop (atomic)
      void outputs_changed(uint32_t index) override {
        for (uint32_t k = 0; k < pool->manager().companion_count(index); ++k) (void)audio->connections_changed(pool->manager().companion(index, k));
        __atomic_fetch_or(&changed, 1u << index, __ATOMIC_ACQ_REL);
      }
    } gpu_output_sink;
    gpu_output_sink.pool = &gpu_pool;
    gpu_output_sink.audio = &audio;
    if (gpu_pool.manager().is_hybrid()) {
      uint32_t watched = 0, acpi_nodes = 0;
      for (uint32_t i = 0; i < gpu_pool.count(); ++i) {
        const hardware::GpuAdapter& a = gpu_pool.manager().topology().adapter(i);
        if (a.kind != hardware::GpuKind::Discrete || static_cast<int32_t>(i) == gpu_pool.manager().display_index() || !gpu_hotplug.watch(i)) continue;
        ++watched;
#ifdef TCOS_ACPI_EVENTS
        if (acpi_events) {
          hardware::PciAddress bridge;
          const Optional<hardware::PciAddress> bridge_hint = hardware::pci_find_upstream_bridge(pci, a.device.address, &bridge) ? Optional<hardware::PciAddress>(bridge) : Optional<hardware::PciAddress>();
          const hardware::GpuAcpiNodes nodes = gpu_hotplug.watch_acpi(i, acpi_events->interpreter(), a.device.address, bridge_hint);
          if (nodes.device) { ++acpi_nodes; (void)acpi_events->enable_wake(nodes.device); }
          if (nodes.bridge) { ++acpi_nodes; (void)acpi_events->enable_wake(nodes.bridge); }
          const int32_t igpu = gpu_pool.manager().topology().find_first(hardware::GpuKind::Integrated);
          if (igpu >= 0)
            if (acpi::Node* video = acpi_events->find_pci_device(pci, gpu_pool.manager().topology().adapter(static_cast<uint32_t>(igpu)).device.address))
              (void)gpu_hotplug.watch_node(i, video, hardware::GpuAcpiRole::OtherAdapter);
        }
#endif
      }
      if (watched) {
        (void)gpu_hotplug.add_listener(&gpu_output_sink);
#ifdef TCOS_ACPI_EVENTS
        if (acpi_events && acpi_nodes && !acpi_events->add_listener(&gpu_hotplug)) acpi_nodes = 0;
#endif
        Entry(Level::Info, "GPU").text("hot plug on the discrete GPU: ").text(acpi_nodes ? "ACPI notifications" : "no ACPI notifications (the tables name no GPU device)")
            .text(", polling off");
      }
    }
#ifdef TCOS_ACPI_EVENTS
    // USB-C connectors through UCSI (the PNP0CA0 / USBC000 device): its own thread starts the policy manager and follows the changes the firmware
    // notifies (or that it finds by looking); the computer manager's hardware list shows the connectors.
    hardware::KernelUcsiClock ucsi_clock;
    UniquePointer<hardware::AcpiUcsiTransport> ucsi_transport;
    UniquePointer<hardware::UcsiCore> ucsi_core;
    UniquePointer<hardware::UsbTypeCSystem> usb_type_c;
    kernel::Thread* usb_type_c_thread = nullptr;
    if (acpi_events) {
      acpi::Node* ucsi_device[1] = {};
      if (hardware::AcpiUcsiTransport::find_devices(acpi_events->interpreter(), ArrayView<acpi::Node*>(ucsi_device)) != 0) {
        ucsi_transport = UniquePointer<hardware::AcpiUcsiTransport>::make(shared_allocator, acpi_events->interpreter(), acpi_host, ucsi_device[0]);
        if (ucsi_transport && ucsi_transport->initialize()) {
          ucsi_core = UniquePointer<hardware::UcsiCore>::make(shared_allocator, *ucsi_transport, ucsi_clock);
          if (ucsi_core) usb_type_c = UniquePointer<hardware::UsbTypeCSystem>::make(shared_allocator, shared_allocator, *ucsi_core, ucsi_clock, ucsi_device[0]);
        }
        if (usb_type_c) {
          const bool notified = acpi_events->add_listener(usb_type_c.get());
          inventory.set_usb_type_c(usb_type_c.get());
          if (kernel::running()) usb_type_c_thread = kernel::spawn(&hardware::UsbTypeCSystem::thread_main, usb_type_c.get(), "usb-c");
          Entry(Level::Ok, "USB-C").text("UCSI ").dec(ucsi_transport->version() >> 8).text(".").dec((ucsi_transport->version() >> 4) & 15).text(", mailbox at ").hex(ucsi_transport->mailbox_address())
              .text(notified ? ", firmware notifications" : ", polled");
        } else {
          Entry(Level::Info, "USB-C").text("a UCSI device is described but its mailbox or _DSM is not usable");
        }
      }
    }
#endif
    if (!acpi_backlight_ptr) {
      hardware::IntelRenderHardware render;
      if (hardware::IntelGpu* intel = system_gpu.intel_gpu(); intel && intel->render_hardware(&render) && render.registers) {
        pch_backlight = UniquePointer<hardware::IntelPchBacklight>::make(shared_allocator, *render.registers);
        if (pch_backlight && pch_backlight->initialize()) {
          desktop.set_backlight(pch_backlight.get());
          Entry(Level::Ok, "Display").text("backlight: Intel PCH PWM");
        }
      }
    }
#ifdef TCOS_ACPI_EVENTS
    // The ambient light sensor of the firmware (ACPI0008) next to the sensor hubs found on I2C.
    UniquePointer<hardware::AcpiAmbientLight> acpi_light;
    if (acpi_events) {
      acpi::Node* lights[2];
      const uint32_t found = hardware::AcpiAmbientLight::find_devices(acpi_events->interpreter(), lights, 2);
      for (uint32_t i = 0; i < found && !acpi_light; ++i) {
        auto candidate = UniquePointer<hardware::AcpiAmbientLight>::make(shared_allocator, acpi_events->interpreter(), lights[i]);
        if (candidate && candidate->initialize()) acpi_light = static_cast<UniquePointer<hardware::AcpiAmbientLight>&&>(candidate);
      }
      if (acpi_light && sensors.add(acpi_light.get())) Entry(Level::Ok, "Sensor").text("ambient light sensor through ACPI");
    }
    // The Steam Deck's platform device (VLV0100, docs/ValveHardware.md): its fan, battery temperature and USB-C PD voltage join the hardware
    // monitor as the embedded controller's sensors, and its USB-C notifications are counted.
    UniquePointer<hardware::SteamDeckAcpi> steam_deck_acpi;
    if (acpi_events) {
      if (acpi::Node* vlv = hardware::SteamDeckAcpi::find_device(acpi_events->interpreter())) {
        steam_deck_acpi = UniquePointer<hardware::SteamDeckAcpi>::make(shared_allocator, acpi_events->interpreter(), vlv);
        if (steam_deck_acpi && steam_deck_acpi->initialize()) {
          (void)acpi_events->add_listener(steam_deck_acpi.get());
          hardware::SystemHardwareMonitor* board = hardware::system_hardware_monitor();
          if (board && !board->embedded_controller()) board->set_embedded_controller(steam_deck_acpi.get());
          Entry e(Level::Ok, "Platform");
          e.text("Steam Deck (VLV0100)");
          if (const Optional<uint32_t> rpm = steam_deck_acpi->fan_rpm(0)) e.text(", fan ").dec(*rpm).text(" rpm");
          if (const Optional<int32_t> mc = steam_deck_acpi->temperature_millicelsius(0)) e.text(", battery ").dec(static_cast<uint32_t>(*mc / 1000)).text(" C");
          if (const Optional<uint32_t> limit = steam_deck_acpi->charge_limit_percent()) e.text(", charge limit ").dec(*limit).text("%");
        } else {
          steam_deck_acpi = UniquePointer<hardware::SteamDeckAcpi>();
        }
      }
    }
#endif
#ifdef TCOS_POWER
    // Power management: the processor's speed range and idle states under a profile that follows the battery, and a ceiling on the speed when something runs hot.
    hardware::HostMsr host_msr;
    hardware::CpuPowerCaps power_caps = hardware::probe_cpu_power_caps();
    hardware::CpuPower cpu_power(host_msr);
    struct CpuCeiling final : hardware::IThermalActuator {
      hardware::CpuPower* cpu = nullptr;
      bool set_ceiling_percent(uint32_t percent) override { return cpu && cpu->set_ceiling_percent(percent); }
    } cpu_ceiling;
    cpu_ceiling.cpu = &cpu_power;
    hardware::PowerManager power_manager(cpu_power, power_caps, kernel::set_idle_mwait_hint);
    hardware::ThermalManager thermal(&cpu_ceiling);
    hardware::CpuThermalSource cpu_thermal(&pci);
    thermal.add(&cpu_thermal);
    if (hardware::IntelPchThermal* pch_thermal = system_chipset.pch_thermal()) thermal.add(pch_thermal);
    UniquePointer<hardware::AcpiThermalZone> thermal_zones[4];
    const bool power_ok = cpu_power.initialize(power_caps);
    if (power_ok) {
      power_manager.start();
      Entry(Level::Ok, "Power").text(cpu_power.uses_hwp() ? "hardware P-states: ratios " : "SpeedStep: ratios ").dec(cpu_power.lowest_ratio()).text(" to ").dec(cpu_power.highest_ratio()).text(" (x100 MHz), profile ").text(hardware::power_profile_name(power_manager.profile()));
      Entry(Level::Info, "Power").text("idle cores wait with ").text(hardware::CpuPower::idle_hint(power_caps, power_manager.profile()) == 0xFFFFFFFFu ? "HLT" : "MWAIT");
    } else {
      Entry(Level::Info, "Power").text("no speed control on this processor (a virtual machine, or no HWP / SpeedStep)");
    }
#ifdef TCOS_ACPI_EVENTS
    if (acpi_events) {
      acpi::Node* zones[4];
      const uint32_t found = hardware::AcpiThermalZone::find_zones(acpi_events->interpreter(), zones, 4);
      for (uint32_t i = 0; i < found; ++i) {
        thermal_zones[i] = UniquePointer<hardware::AcpiThermalZone>::make(shared_allocator, acpi_events->interpreter(), zones[i]);
        if (thermal_zones[i]) thermal.add(thermal_zones[i].get());
      }
      if (found) Entry(Level::Info, "Power").dec(found).text(" ACPI thermal zone(s)");
    }
#endif
    uint64_t power_battery_ms = 0;
    bool thermal_warned = false;
#endif
    // The battery for the desktop (its icon in the taskbar, Battery Settings, the Batteries group of the computer manager): the charge as the
    // hardware monitor reads it, and whichever charge limit the firmware has. The Steam Deck's limit is given the kept one here (the Framework
    // EC's and the laptops' got theirs when they were found).
    SystemBattery system_battery(charge_limit_store);
    system_battery.set_status_reader([](void* m) { return static_cast<SystemMonitor*>(m)->battery(); }, &monitor);
    UniquePointer<hardware::FrameworkChargeLimitControl> framework_charge_limit;
    if (chrome_ec.stack().framework()) {
      framework_charge_limit = UniquePointer<hardware::FrameworkChargeLimitControl>::make(shared_allocator, chrome_ec.stack());
      system_battery.set_control(framework_charge_limit.get());
    }
#ifdef TCOS_ACPI_EVENTS
    if (!system_battery.control() && laptop_charge_limit) system_battery.set_control(laptop_charge_limit->control());
    UniquePointer<hardware::SteamDeckChargeLimitControl> steam_deck_charge_limit;
    if (!system_battery.control() && steam_deck_acpi) {
      steam_deck_charge_limit = UniquePointer<hardware::SteamDeckChargeLimitControl>::make(shared_allocator, *steam_deck_acpi);
      system_battery.set_control(steam_deck_charge_limit.get());
      if (steam_deck_charge_limit && system_battery.restore()) Entry(Level::Info, "Platform").text("Steam Deck: battery charge limit restored");
    }
#endif
    desktop.set_battery(&system_battery);
    inventory.set_battery(&system_battery);
    desktop.set_system_monitor(&monitor);
    desktop.set_clock_source(read_local_time, st);
    desktop.set_diagnostic_output(console::debug_puts);
    // Three threads: this one reads input and the clock (firmware calls must stay on the boot core), a render
    // thread redraws whenever something changed, and a handler thread runs what buttons and menus fire - so a
    // slow click handler can freeze neither the screen nor the pointer.
    // The windows that were open at the last shutdown come back (files that are gone are skipped).
    const uint32_t browser_items = desktop.restore_browser_data();   // the web browser's cookies and localStorage
    if (browser_items) Entry(Level::Info, "Desktop").text("restored ").dec(browser_items).text(" cookie(s) and stored item(s) of the web browser");
    const uint32_t restored = desktop.restore_session();
    if (restored) Entry(Level::Info, "Desktop").text("restored ").dec(restored).text(" window(s) from the last session");
    console::set_screen_output(false);   // the desktop has the screen from here: what the kernel says goes to the debug console only (a panic takes the screen back)
    const bool threaded = desktop.start();
    if (!threaded) Entry(Level::Warning, "Desktop").text("could not start the render and handler threads; running single-threaded");
    uint64_t clock_synced_us = hardware::uptime_us(), iommu_looked_us = 0;
    while (!desktop.shutdown_requested()) {
      if (hardware::uptime_us() - clock_synced_us >= 60000000ull) {   // once a minute, against drift
        sync_wall_clock(st);
        clock_synced_us = hardware::uptime_us();
      }
      if (hardware::uptime_us() - iommu_looked_us >= 250000) {
        iommu_looked_us = hardware::uptime_us();
        report_iommu_faults();
      }
      hardware_test.main_thread_alive();
      if (hardware_test.end_requested()) desktop.request_shutdown();   // the runner of a hardware test asked, or the test ended
      if (hyperv.take_shutdown_request(&hyperv_restart)) desktop.request_shutdown();   // the Hyper-V manager asked
      if (vmware_tools.take_shutdown_request(&vmware_restart)) desktop.request_shutdown();   // so did VMware
      if (process::windowsabi::take_system_shutdown(&program_restart)) desktop.request_shutdown();   // so did a Windows program (InitiateSystemShutdown, ExitWindowsEx)
#ifdef TCOS_INTEL_NPU
      if (system_npu.intel_executor()) {   // the NPU's messages, MMU faults and watchdogs: looked at when its MSI came (and now and then in case one was lost); a hung NPU is reset
        static uint32_t npu_recoveries = 0, npu_seen = 0;
        const uint32_t npu_arrived = __atomic_load_n(&g_intel_npu_interrupts, __ATOMIC_ACQUIRE);
        if (npu_arrived != npu_seen) {
          npu_seen = npu_arrived;
          system_npu.intel_executor()->notify_interrupt();
        }
        system_npu.intel_executor()->poll();
        for (; npu_recoveries < system_npu.intel_executor()->recoveries(); ++npu_recoveries) Entry(Level::Warning, "NPU").text("reset after a fault or a hang");
      }
#endif
#ifdef TCOS_AMD_VEGAM
      if (vega_m) {   // the Vega M's interrupt ring: faults wedge the ring they came from. With MSI the ring is read when an interrupt came (and now and then in case one was lost)
        static uint32_t vega_seen = 0, vega_idle = 0;
        const uint32_t arrived = __atomic_load_n(&g_vega_interrupts, __ATOMIC_ACQUIRE);
        if (!vega_msi_working || arrived != vega_seen || ++vega_idle >= 250) {
          vega_seen = arrived;
          vega_idle = 0;
          vega_m->service_interrupts();
        }
        // A display plugged into or pulled out of one of the card's outputs: say so, on the debug console and as a toast, and light it up / switch it off. (The card's outputs are not part
        // of the desktop layout: the lit output shows the test picture.)
        hardware::AmdVegaM::HotplugEvent plug;
        while (vega_m->take_hotplug(&plug)) {
          // "HDMI-A-1" where the video BIOS says what the pin is, else "output 2"
          FixedString<32> where;
          if (plug.has_connector) {
            char connector_name[16];
            hardware::AtomConnectors::name(plug.connector, ArrayView<char>(connector_name, sizeof connector_name));
            where.assign(connector_name);
          } else {
            where.assign("output ");
            where.append_uint(plug.pin + 1);
          }
          FixedString<192> text;
          if (plug.throttled) {
            text.assign("Hot plug detection of ");
            text.append(where.c_str());
            text.append(" on the Radeon RX Vega M is switched off: it kept changing");
          } else {
            // (what the monitor says it is, when it is just connected and the connector has DDC lines to ask over)
            FixedString<64> monitor;
            const bool known = plug.connected && plug.has_connector && describe_vega_monitor(*vega_m, plug.connector, shared_allocator, &monitor);
            text.assign(plug.connected ? "A display " : "A display was disconnected from ");
            if (known) {
              text.append("(");
              text.append(monitor.c_str());
              text.append(") ");
            }
            if (plug.connected) text.append("was connected to ");
            text.append(where.c_str());
            text.append(" of the Radeon RX Vega M");
          }
          // A display plugged in: lit up with the mode it prefers and a test picture (the desktop is not drawn on it); one pulled out: switched off.
          if (plug.has_connector && !plug.throttled && plug.pin < 6) {
            if (plug.connected && vega_lit_crtc[plug.pin] == 0xFF) {
              hardware::AmdVegaM::LightUp lit;
              if (vega_m->light_up(plug.connector, 0xFF, &lit)) {
                vega_lit_crtc[plug.pin] = lit.crtc;
                text.append(": lit ");
                text.append_uint(lit.width);
                text.append("x");
                text.append_uint(lit.height);
              } else {
                text.append(": not lit (step ");
                text.append_uint(static_cast<uint32_t>(lit.failed));
                text.append(", mode set stage ");
                text.append_uint(static_cast<uint32_t>(lit.set.failed));
                text.append(")");
              }
            } else if (!plug.connected && vega_lit_crtc[plug.pin] != 0xFF) {
              vega_m->disable_mode(plug.connector, vega_lit_crtc[plug.pin]);
              vega_lit_crtc[plug.pin] = 0xFF;
            }
          }
          console::debug_puts("Vega M: ");
          console::debug_puts(StringView(text.c_str()));
          console::debug_puts("\n");
          desktop.notify(StringView("Display"), StringView(text.c_str()), plug.throttled ? gui::NoticeKind::Warning : gui::NoticeKind::Information);
        }
      }
#endif
#ifdef TCOS_BLUETOOTH
      if (bluetooth) {
        static uint32_t bluetooth_idle = 0;
        if (++bluetooth_idle >= 25) {                                // (about every 100 ms: events read, controllers plugged in or pulled out noticed)
          bluetooth_idle = 0;
          bluetooth->step(true);
          if (bluetooth->bonds().revision() != bluetooth_bonds_saved) {               // (a device was paired or forgotten: the keys are kept)
            bluetooth_bonds_saved = bluetooth->bonds().revision();
            bluetooth->save_bonds();
          }
        }
      }
#endif
#ifdef TCOS_ISH
      if (ish) ish->poll();
#endif
      {
        // The GPUs nobody uses go to sleep (and, where the platform can, lose their power) once they have been idle long enough.
        static uint64_t gpu_service_ms = 0;
        const uint64_t now_ms = hardware::uptime_us() / 1000;
        if (now_ms - gpu_service_ms >= 1000) {
          gpu_service_ms = now_ms;
          (void)gpu_pool.manager().service(now_ms);
        }
        // Monitors plugged into a sleeping GPU: what the firmware reported (and polls, when on) is checked; a change is shown.
        (void)gpu_hotplug.service(now_ms);
        const uint32_t outputs_changed = __atomic_exchange_n(&gpu_output_sink.changed, 0u, __ATOMIC_ACQ_REL);
        if (outputs_changed) {
          if (monitors.poll()) desktop.apply_monitor_changes();
          for (uint32_t i = 0; i < gpu_pool.count(); ++i) {
            if (!(outputs_changed & (1u << i)) || gpu_pool.node(i)->gpu || !gpu_pool.node(i)->probe) continue;
            const uint32_t connected = gpu_pool.probe_connected_outputs(i);
            Entry(Level::Info, "GPU").text(gpu_pool.node(i)->probe->name()).text(": ").dec(connected).text(" monitor(s) on its own outputs");
            if (connected) desktop.notify(StringView("Display"), StringView("A monitor is connected to a port of the discrete GPU; this system cannot show a picture on it yet"),
                                          gui::NoticeKind::Information);
          }
        }
      }
#ifdef TCOS_POWER
      {
        const uint64_t now_ms = hardware::uptime_us() / 1000;
        if (power_ok && now_ms - power_battery_ms >= 10000) {                   // the battery is a few reads of the embedded controller: every ten seconds
          power_battery_ms = now_ms;
          const desktop::TaskBattery tb = monitor.battery();
          hardware::BatteryStatus status;
          status.present = tb.present;
          status.percent = tb.percent;
          status.state = tb.state == desktop::ChargeState::Charging ? hardware::BatteryState::Charging : tb.state == desktop::ChargeState::Discharging ? hardware::BatteryState::Discharging :
                         tb.state == desktop::ChargeState::Full ? hardware::BatteryState::Full : tb.state == desktop::ChargeState::NotCharging ? hardware::BatteryState::NotCharging : hardware::BatteryState::Unknown;
          gpu_pool.manager().set_power_status(!status.present ? hardware::PowerSource::Unknown : status.state == hardware::BatteryState::Discharging ? hardware::PowerSource::Battery : hardware::PowerSource::Ac,
                                              status.percent < 0 ? 100 : static_cast<uint8_t>(status.percent > 100 ? 100 : status.percent), power_manager.profile() == hardware::PowerProfile::PowerSaver);
          if (power_manager.update(status, now_ms)) desktop.notify("Power", power_manager.profile() == hardware::PowerProfile::PowerSaver ? "Battery is low: power saver profile" : "Balanced power profile", gui::NoticeKind::Information);
        }
        if (thermal.poll(now_ms)) {
          if (thermal.ceiling_percent() < 100 && !thermal_warned) {
            thermal_warned = true;
            desktop.notify("Temperature", "The machine is hot; the processor is slowed down", gui::NoticeKind::Warning);
          } else if (thermal.ceiling_percent() == 100) {
            thermal_warned = false;
          }
        }
        if (thermal.critical() && !desktop.shutdown_requested()) {
          desktop.notify("Temperature", "Critical temperature: shutting down", gui::NoticeKind::Error);
          desktop.request_shutdown();
        }
      }
#endif
#ifdef TCOS_ACPI_EVENTS
      if (usb_type_c && !usb_type_c_thread) usb_type_c->poll(hardware::uptime_us() / 1000);   // (no thread: the loop looks at USB-C)
      if (acpi_events) {
        static uint32_t acpi_idle = 0;
        // the events are read when the SCI came, and every so often regardless (about every 100 ms: a few port reads), in case it did not
        if (__atomic_exchange_n(&acpi_sci.pending, 0, __ATOMIC_ACQ_REL) || ++acpi_idle >= 25) {
          acpi_idle = 0;
          acpi_events->poll();
          if (acpi_sci_working && acpi_ioapic) {
            const uint64_t flags = kernel::irq_save();                // (the index and data registers are a pair: not while the handler could use them)
            acpi_ioapic->mask(acpi_sci.gsi, false);
            kernel::irq_restore(flags);
          }
        }
        static AcpiButtonSink acpi_seen;
        if (acpi_buttons.power != acpi_seen.power) {
          acpi_seen.power = acpi_buttons.power;
          Entry(Level::Info, "ACPI").text("power button");
          desktop.request_shutdown();
        }
        if (acpi_buttons.sleep != acpi_seen.sleep) {
          acpi_seen.sleep = acpi_buttons.sleep;
          desktop.notify(StringView("Power"), StringView("Sleep button pressed (this system cannot sleep yet)"), gui::NoticeKind::Information);
        }
        if (acpi_buttons.lid_closed != acpi_seen.lid_closed || acpi_buttons.lid_opened != acpi_seen.lid_opened) {
          const bool closed = acpi_buttons.lid_closed != acpi_seen.lid_closed;
          acpi_seen.lid_closed = acpi_buttons.lid_closed;
          acpi_seen.lid_opened = acpi_buttons.lid_opened;
          Entry(Level::Info, "ACPI").text(closed ? "lid closed" : "lid opened");
          desktop.set_display_blanked(closed);                       // (the backlight goes out with the lid)
          desktop.notify(StringView("Lid"), StringView(closed ? "The lid was closed" : "The lid was opened"), gui::NoticeKind::Information);
        }
      }
#endif
#ifdef TCOS_THUNDERBOLT
      for (ThunderboltController& tb : thunderbolt_controllers) {
        if (tb.startup && tb.startup->finished() && finish_thunderbolt(tb)) arm_thunderbolt_wake(tb);
        if (tb.driver && !tb.startup) {
          // with MSI the channel is read when an interrupt came (and now and then in case one was lost)
          const uint32_t tb_arrived = tb.driver->interrupts();
#ifdef TCOS_THUNDERBOLT_RUNTIME_PM
          if (tb.idle_since == 0) tb.idle_since = hardware::uptime_us();
          if (tb.asleep) {
            // the wake: the firmware's notification (an ACPI event polled below) or, failing that, the PME status of the function
            if ((tb.wake && tb.wake->wakes != tb.wakes_seen) || tb.driver->wake_pending()) {
              if (tb.wake) tb.wakes_seen = tb.wake->wakes;
              tb.asleep = tb.driver->resume() != hardware::ThunderboltDriver::Outcome::Started;
              tb.idle_since = hardware::uptime_us();
              Entry e(tb.asleep ? Level::Warning : Level::Info, "Thunderbolt");
              thunderbolt_entry(e, tb).text(tb.asleep ? "did not come back from runtime suspend" : "back from runtime suspend");
            }
          }
          if (!tb.asleep)
#endif
          if (!tb.msi_working || tb_arrived != tb.interrupts_seen || ++tb.idle >= 250) {
            tb.interrupts_seen = tb_arrived;
            tb.idle = 0;
            tb.driver->poll();
            if (tb.driver->usb4()) tb.driver->usb4()->tick(hardware::uptime_us() / 1000);       // (the bandwidth groups' timers)
            if (tb.policy) tb.policy->step();                                                   // (tunnels for new devices, the user's answers, displays)
            if (tb.net) tb.net->poll();
          }
#ifdef TCOS_THUNDERBOLT_RUNTIME_PM
          // Idle (no device, no other host, the firmware allows it) for half a minute: sleep, with the wake armed in ACPI so that a plugged in cable is noticed.
          if (!tb.asleep) {
            const uint64_t tb_now = hardware::uptime_us();
            if (tb.driver->device_count() != 0 || tb.driver->xdomain_count() != 0 || !tb.wake || !tb.wake->controller) {
              tb.idle_since = tb_now;
            } else if (tb_now - tb.idle_since >= 30000000ull && tb.driver->runtime_allowed()) {
              tb.idle_since = tb_now;                                  // (whatever happens, the next try is half a minute away)
              if (tb.driver->runtime_suspend(true)) {
                tb.asleep = true;
                Entry e(Level::Info, "Thunderbolt");
                thunderbolt_entry(e, tb).text(tb.driver->wake_armed() ? "runtime suspend, wake armed" : "runtime suspend");
              }
            }
          }
#endif
          if (tb.wake) {
            if (tb.wake->wakes != tb.wakes_seen) {
              tb.wakes_seen = tb.wake->wakes;
              Entry e(Level::Info, "Thunderbolt");
              thunderbolt_entry(e, tb).text("woken by the firmware's notification");
              tb.driver->poll();                                     // (what woke it is in the control channel)
            }
          }
          const uint64_t now_devices = tb.driver->device_count();
          if (now_devices != tb.devices) {
            const char* connected = tb.policy ? "A USB4 or Thunderbolt device was connected" : "A Thunderbolt device was connected (not authorized: no PCIe tunnel)";
            desktop.notify(StringView("Thunderbolt"), StringView(now_devices > tb.devices ? connected : "A Thunderbolt device was removed"), gui::NoticeKind::Information);
            tb.devices = now_devices;
          }
        }
      }
      if (thunderbolt_prompts) thunderbolt_prompts->pump();
#endif
      uint32_t tools_width, tools_height;
      if (vmware_tools.take_resolution(&tools_width, &tools_height)) on_vbox_display_request(&vbox_display, tools_width, tools_height);
      if (const uint64_t now_us = hardware::uptime_us(); now_us - camera_sources_us >= 20000) {
        camera_sources_us = now_us;
        pipewire::CameraSources::Camera list[pipewire::CameraSources::kMaxCameras];
        uint32_t listed = 0;
        for (uint32_t i = 0; i < cameras.count() && listed < pipewire::CameraSources::kMaxCameras; ++i)
          if (SharedPointer<hardware::ICamera> c = cameras.share(i)) list[listed++] = pipewire::CameraSources::Camera{cameras.id(i), util::move(c)};
        camera_sources.update(ArrayView<const pipewire::CameraSources::Camera>(list, listed), now_us);
        if (screen_source.watcher_came()) desktop.window().invalidate();      // (a frame for the new watcher, even of a still screen)
        if (screen_source.desktop_returned(now_us)) desktop.window().invalidate();      // (a program stopped presenting: the desktop again)
        screen_source.keep_alive(now_us);      // (a still screen: its last frame again once a second)
      }
      if (threaded) {
        desktop.pump(hardware::uptime_us());
      } else {
        desktop.step(hardware::uptime_us());
      }
      hardware::delay_us(4000);
    }
    desktop_restart = desktop.restart_requested();
#ifdef TCOS_ACPI_EVENTS
    if (usb_type_c_thread) {                                         // (its waits are all bounded: it ends within a command timeout)
      usb_type_c->request_stop();
      kernel::join(usb_type_c_thread);
    }
    inventory.set_usb_type_c(nullptr);
    if (acpi_sci_working && acpi_ioapic) {                           // (before the handler's state goes)
      acpi_ioapic->mask(acpi_sci.gsi, true);
      kernel::set_device_interrupt_handler(kernel::kVectorAcpiSci, acpi_sci_device, nullptr, nullptr);
      kernel::unregister_io_device(acpi_sci_device);
    }
#endif
#ifdef TCOS_THUNDERBOLT
    for (ThunderboltController& tb : thunderbolt_controllers) {
      tb.startup = UniquePointer<hardware::ThunderboltStartup>();   // (waits for a controller that is still being brought up)
      if (tb.wake && tb.wake->controller) acpi_events->disable_wake(tb.wake->controller);
      if (tb.link) tb.link->detach();                // (the network interface list keeps the entry; it stops using the connection before that goes)
      if (tb.msix || tb.msi) {                      // (before the driver goes: the handler holds a pointer to it)
        kernel::set_io_device_retarget(tb.io_device, nullptr, nullptr);   // (waits for a move in progress: it uses the MSI objects)
        tb.msix = UniquePointer<hardware::PciMsix>();
        tb.msi = UniquePointer<hardware::PciMsi>();
        kernel::set_device_interrupt_handler(tb.vector, tb.io_device, nullptr, nullptr);
        kernel::set_device_interrupt_handler(static_cast<uint8_t>(tb.vector + 1), tb.io_device, nullptr, nullptr);
        kernel::unregister_io_device(tb.io_device);
      }
    }
#endif
    desktop.save_browser_data();
    if (registry_writer.thread) {
      __atomic_store_n(&registry_writer.stop, true, __ATOMIC_RELEASE);
      kernel::join(registry_writer.thread);
      registry_writer.thread = nullptr;
    }
    if (process::windowsabi::registry_detach_storage()) Entry(Level::Info, "Shutdown").text("registry saved");
    else Entry(Level::Warning, "Shutdown").text("could not save the registry: the changes since the last save are lost");
    const uint32_t kept = desktop.save_session();   // what is open now, for the next start
    Entry(Level::Info, "Desktop").text("saved ").dec(kept).text(" window(s) for the next session");
    guest.stop_service();  // (VirtualBox's resize requests touch the desktop)
    Entry(Level::Info, "Shutdown").text("guest services stopped");
    input.stop_service();  // (its notices touch the desktop)
    Entry(Level::Info, "Shutdown").text("input service stopped");
    desktop.stop();  // before anything else draws on the screen: the render thread is the renderer's only user
    inventory.set_battery(nullptr);   // (the battery goes before the inventory)
    Entry(Level::Info, "Shutdown").text("desktop threads stopped");
#ifdef TCOS_ACPI_EVENTS
    desktop.set_graphics_switch(nullptr);   // (the switch goes before the desktop)
#endif
    });
  } else {
    console::puts("No desktop (no graphics display). Press any key to shut down.\n");
    wait_for_key(st, input, ~0ull >> 1);
  }

  // Orderly shutdown, back on the console. Services stop before the hardware under them, and storage
  // is flushed before the devices are handed back to the firmware.
  if (gpu) {
    if (monitors.layout().count() > 1) monitors.show_single_display();   // the console is a screen of one monitor
    console::set_screen_output(true);
    console::use_gpu(gpu);
    console::puts("TheoryCraftOS: shutting down\n");
  }
  audio_router.stop_service();   // (it points the mixer and the hub at devices)
  capture_hub.reset();
  mixer.reset();   // the mixer thread ends before its audio device goes
  cameras.stop_service();
  usb_serial.stop_service();      // (before the ports it adds to stop)
  serial_ports.stop_service();
  parallel_ports.stop_service();
  guest.stop_service();
  hyperv.stop_service();
  vmware_tools.stop();
  printers.stop_service();   // (its thread ends before the threads do: joining it afterwards would wait for ever)
  hardware_test.stop_network();   // (the last of the log that leaves the machine)
  process::set_system_sockets(nullptr);
  network::set_system_network_stacks(nullptr);
  stacks.clear();  // the stacks go before the NICs underneath them
#ifdef TCOS_SELFTESTS
  stack_demo.reset();
#endif
  Entry(Level::Ok, "Shutdown").text("network stacks stopped");
  // The virtio-gpu's interrupts end before the kernel does: after that the firmware's interrupt table is back, and a message to our vector would hit it.
  if (hardware::VirtioGpu* virtio = system_gpu.virtio_gpu()) virtio->disable_interrupts();
  for (uint32_t i = 0; i < storage.count(); ++i) storage.at(i)->stop_interrupts();   // (the same for the disks: their last flush is polled)
  kernel::stop();  // threads end here; the rest of shutdown talks to the firmware
  Entry(Level::Ok, "Shutdown").text("threads stopped");
  i2c_hid.stop(input.mice());
  input.mice().remove(&pen_mouse);
  input.shutdown();
  desktop::set_system_entropy(nullptr);
  guest.shutdown();
  hyperv.shutdown();
  for (uint32_t i = 0; i < storage.count(); ++i) {
    hardware::IStorageDevice& device = *storage.at(i);
    if (device.info().read_only) continue;
    if (!device.flush()) Entry(Level::Warning, "Shutdown").text("could not flush ").text(device.name());
  }
  storage.shutdown();
  Entry(Level::Ok, "Shutdown").text("storage flushed and released");
  audio.shutdown();
  cameras.shutdown();
  serial_ports.shutdown();
  parallel_ports.shutdown();
#ifdef TCOS_AMD_VEGAM
  if (hardware::AmdGpu* display = system_gpu.amd_gpu()) display->set_native_display(nullptr);   // (gives the firmware's framebuffer back before the card is stopped)
  vega_m = UniquePointer<hardware::AmdVegaM>();
  if (vega_msi) {   // (after the card stopped posting)
    vega_msi = UniquePointer<hardware::PciMsi>();
    detach_device_interrupt(kernel::kVectorAmdVegaM, &vega_io_device);
  }
#endif
  video_codecs.shutdown();
  network.shutdown();
  printers.shutdown();
  system_npu.stop_devices();   // (it can reach memory while its firmware runs)
  usb.shutdown();  // resets the USB controllers and returns them to the firmware
  Entry(Level::Ok, "Shutdown").text("USB and network released");
  report_iommu_faults();
  (void)allocator.set_device_memory_observer(nullptr);
  dma_protection.stop();   // the firmware has the devices again

  allocator.deallocate(allocator.allocate(1));  // exercise the pool once
  ram.shutdown();
  cpu.shutdown();
  if (hardware::VirtioGpu* virtio = system_gpu.virtio_gpu(); virtio && virtio->timeouts())
    Entry(Level::Warning, "Shutdown").text("virtio-gpu: ").dec(virtio->timeouts()).text(" commands timed out (the host display was not answering)");
  Entry(Level::Ok, "Shutdown").text("powering off");
  (void)hardware::QemuTestExit::exit_pending();      // (an unattended run: QEMU ends with the program's result instead)

  st->runtime_services->reset_system((hyperv_restart || vmware_restart || program_restart || desktop_restart || (hardware_test.end_requested() && hardware_test.restart_at_end())) ? efi::ResetType::Cold : efi::ResetType::Shutdown, efi::kSuccess, 0, nullptr);
  for (;;) cpu.halt();
}
