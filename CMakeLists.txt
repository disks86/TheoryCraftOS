# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

cmake_minimum_required(VERSION 3.20)

# Select the UEFI cross toolchain unless the caller supplied one.
# -DTCOS_ARCH=aarch64 picks the AArch64 toolchain (and the AArch64 image, see cmake/aarch64.cmake), -DTCOS_ARCH=riscv64
# the RISC-V one (cmake/riscv64.cmake), -DTCOS_ARCH=loongarch64 the LoongArch one (cmake/loongarch64.cmake).
set(TCOS_ARCH "x86_64" CACHE STRING "Target architecture: x86_64, aarch64, riscv64 or loongarch64")
if(NOT CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/toolchain-${TCOS_ARCH}-uefi.cmake)
endif()

project(TheoryCraftOS LANGUAGES C CXX ASM)
# win32k: every .cpp of src/Process/Win32k (the Direct3D thunks in Dxg/ too) is part of the kernel; new files are picked up when CMake is configured again.
file(GLOB WIN32K_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/Process/Win32k/*.cpp ${CMAKE_SOURCE_DIR}/src/Process/Win32k/Dxg/*.cpp)
set(TCOS_SMP 4 CACHE STRING "Cores of the QEMU machine of the run targets")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The kernel image's optimization level. It comes after the build type's own flags, so it decides: empty picks -O2 (no build type, Release,
# RelWithDebInfo, MinSizeRel), and -O1 only for a Debug build, where stepping through the code matters more. -g and the frame pointers are kept
# either way, so backtraces work. -DTCOS_KERNEL_OPT=-O3 (or -O1, -Og...) overrides it. (The host tests build at -O1 with the sanitizers: tests/run_host_tests.sh.)
set(TCOS_KERNEL_OPT "" CACHE STRING "Kernel optimization flag (-O1, -O2, ...); empty: -O1 for a Debug build, -O2 otherwise")
if(TCOS_KERNEL_OPT)
  set(TCOS_KERNEL_OPT_FLAG ${TCOS_KERNEL_OPT})
elseif(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(TCOS_KERNEL_OPT_FLAG -O1)
else()
  set(TCOS_KERNEL_OPT_FLAG -O2)
endif()
message(STATUS "Kernel optimization: ${TCOS_KERNEL_OPT_FLAG}")

include(cmake/jit.cmake)
include(cmake/driver-units.cmake)

if(TCOS_ARCH STREQUAL "aarch64")
  include(cmake/aarch64.cmake)
  return()
endif()
if(TCOS_ARCH STREQUAL "riscv64")
  include(cmake/riscv64.cmake)
  return()
endif()
if(TCOS_ARCH STREQUAL "loongarch64")
  include(cmake/loongarch64.cmake)
  return()
endif()

# Optional boot-time pause for debuggers that cannot use hardware breakpoints.
set(TCOS_DEBUG_WAIT_SECS 0 CACHE STRING
    "Seconds the OS pauses at boot (or until g_debugger_attached=1); 0 disables")

add_executable(BOOTX64
  ${TCOS_DRIVER_SHARED_SOURCES}
  ${TCOS_DRIVER_UNIT_SOURCES}
  ${TCOS_DRIVER_UNIT_LIST_SOURCE}
  src/Kernel/Delay.cpp
  src/Utility/Bounds.cpp
  src/Kernel/Interrupts.cpp
  src/Kernel/Interrupts.S
  src/Kernel/StackSwitch.S
  src/Kernel/UserEntry.S
  src/Kernel/UserMode.cpp
  src/UserModeDemo.cpp
  src/Kernel/Apic.cpp
  src/Kernel/Paging.cpp
  src/Jit/CrossCoreTlbShootdown.cpp
  src/Jit/KernelCodeMemory.cpp
  ${TCOS_JIT_PORTABLE_SOURCES}
  src/Hardware/MmioMapper.cpp
  src/Hardware/Bus/Pci/PciBar.cpp
  src/Kernel/ThreadScheduler.cpp
  src/Hardware/Acpi/Srat.cpp
  src/Hardware/Iommu/AmdViUnit.cpp
  src/Hardware/Iommu/DmaProtection.cpp
  src/Hardware/Iommu/DmaRemapping.cpp
  src/Hardware/Iommu/IommuDeviceTable.cpp
  src/Hardware/Iommu/IommuPageTable.cpp
  src/Hardware/Iommu/IommuStreamTable.cpp
  src/Hardware/Iommu/IommuTopology.cpp
  src/Hardware/Iommu/RiscvIommuUnit.cpp
  src/Hardware/Iommu/SmmuV3Unit.cpp
  src/Hardware/Iommu/VtdUnit.cpp
  src/Kernel/Numa.cpp
  src/CPUScheduler/IoAffinity.cpp
  src/Kernel/Sync.cpp
  src/Kernel/Clipboard.cpp
  src/Kernel/Firmware.cpp
  src/KernelDemo.cpp
  src/ThreadSafetyDemo.cpp
  src/main.cpp
  src/console.cpp
  src/GraphicsConsole.cpp
  src/Allocators/Allocator.cpp
  src/Allocators/PageFrameAllocator.cpp
  src/CPUScheduler/Scheduler.cpp
  src/runtime.cpp
  src/Hardware/CentralProcessingUnit/X86_64Cpu.cpp
  src/Hardware/CentralProcessingUnit/Intel/IntelX64Cpu.cpp
  src/Hardware/CentralProcessingUnit/Intel/IntelGenerations.cpp
  src/Hardware/CentralProcessingUnit/AMD/AmdGenerations.cpp
  src/Hardware/CentralProcessingUnit/Hygon/HygonGenerations.cpp
  src/Hardware/CentralProcessingUnit/Zhaoxin/ZhaoxinGenerations.cpp
  src/Hardware/CentralProcessingUnit/SystemCpu.cpp
  src/Hardware/CentralProcessingUnit/CpuTemperature.cpp
  src/Hardware/Power/CpuPower.cpp
  src/Hardware/Tpm/TpmTis.cpp
  src/Hardware/Tpm/TpmCrb.cpp
  src/Hardware/Tpm/TpmDevice.cpp
  src/Hardware/Tpm/TpmDriver.cpp
  src/Hardware/Power/PowerManager.cpp
  src/Hardware/Power/Thermal.cpp
  src/Hardware/CentralProcessingUnit/X86_64Cpu.S
  src/Hardware/IoPort.cpp
  src/Hardware/RandomAccessMemory/UefiRandomAccessMemory.cpp
  src/Hardware/TextConsole.cpp
  src/Hardware/Acpi/AcpiTables.cpp
  src/Hardware/Acpi/AmlInterpreter.cpp
  src/Hardware/Acpi/EmbeddedController.cpp
  src/Hardware/Acpi/SystemAcpiHost.cpp
  src/Hardware/Acpi/AcpiEvents.cpp
  src/Hardware/Acpi/DellWmiHotkeys.cpp
  src/Hardware/UsbTypeC/UcsiProtocol.cpp
  src/Hardware/UsbTypeC/UcsiCore.cpp
  src/Hardware/UsbTypeC/AcpiUcsiTransport.cpp
  src/Hardware/UsbTypeC/UsbTypeCSystem.cpp
  src/Hardware/UsbTypeC/UsbTypeCText.cpp
  src/Hardware/Backlight/AcpiBacklight.cpp
  src/Hardware/Backlight/IntelPchBacklight.cpp
  src/Hardware/Acpi/IoApic.cpp
  src/Hardware/Acpi/SystemAcpiPorts.cpp
  src/Hardware/Battery/AcpiBattery.cpp
  src/Hardware/Keyboard/KeyCodes.cpp
  src/Hardware/Keyboard/KeyboardBase.cpp
  src/Hardware/Keyboard/CompositeKeyboard.cpp
  src/Hardware/Keyboard/Ps2/Ps2Keyboard.cpp
  src/Hardware/Mouse/MouseBase.cpp
  src/Hardware/Mouse/CompositeMouse.cpp
  src/Hardware/Mouse/Ps2/Ps2Mouse.cpp
  src/Hardware/Bus/Ps2/I8042Controller.cpp
  src/Hardware/Bus/Usb/Hid/HidReportParser.cpp
  src/Hardware/Bus/Usb/Hid/UsbHidInterface.cpp
  src/Hardware/Bus/Virtio/Virtqueue.cpp
  src/Hardware/Bus/Virtio/VirtioPciDevice.cpp
  src/Hardware/Bus/Virtio/VirtioInputDevice.cpp
  src/Hardware/VirtualBox/VmmDev.cpp
  src/Hardware/HyperV/HyperV.cpp
  src/Hardware/HyperV/VmBus.cpp
  src/Hardware/HyperV/HyperVIntegration.cpp
  src/Hardware/HyperV/SystemHyperV.cpp
  src/Hardware/Mouse/VirtualBox/VBoxMouse.cpp
  src/Hardware/Mouse/VMware/VmwareMouse.cpp
  src/Hardware/VMware/Backdoor.cpp
  src/Hardware/VMware/VmwareTools.cpp
  src/Hardware/Guest/PvPanic.cpp
  src/Hardware/Guest/QemuTestExit.cpp
  src/HardwareTest/HardwareTestRequest.cpp
  src/HardwareTest/HardwareTestService.cpp
  src/Hardware/Guest/VirtioRng.cpp
  src/Hardware/Guest/VirtioBalloon.cpp
  src/Hardware/Guest/SystemGuestServices.cpp
  src/Hardware/Keyboard/Usb/UsbHidKeyboard.cpp
  src/Hardware/Keyboard/Usb/UsbHidConsumer.cpp
  src/Hardware/Hid/HidDescriptor.cpp
  src/Hardware/Keyboard/Virtio/VirtioKeyboard.cpp
  src/Hardware/Mouse/Usb/UsbHidMouse.cpp
  src/Hardware/Mouse/Virtio/VirtioMouse.cpp
  src/Hardware/SystemInput.cpp
  src/Hardware/LinuxGamepads.cpp
  src/Hardware/ImageSignalProcessor/IspMath.cpp
  src/Hardware/ImageSignalProcessor/Software/SoftwareImageSignalProcessor.cpp
  src/Hardware/ImageSignalProcessor/SystemImageSignalProcessor.cpp
  src/IspDemo.cpp
  src/NpuDemo.cpp
  src/ContainerDemo.cpp
  src/UtilityDemo.cpp
  src/NetworkDemo.cpp
  src/NetworkStackDemo.cpp
  src/Network/Checksum.cpp
  src/Network/NetworkStack.cpp
  src/Network/NetworkStackIpv6.cpp
  src/Network/EgressQueue.cpp
  src/Network/Snmp/SnmpMessage.cpp
  src/Network/Snmp/SnmpUsm.cpp
  src/Network/Snmp/SnmpTrap.cpp
  src/Network/Ipp/IppMessage.cpp
  src/Network/Ipp/IppExchange.cpp
  src/Network/Http/HttpUrl.cpp
  src/Network/Http/HttpClient.cpp
  src/Network/Http/WebSocket.cpp
  src/Network/Http/AltSvc.cpp
  src/Network/Smb/Ntlm.cpp
  src/Network/RemoteDesktop/EasyPrint.cpp
  src/Network/RemoteDesktop/RemoteSession.cpp
  src/Network/RemoteDesktop/RemoteKeys.cpp
  src/Network/RemoteDesktop/MakeSession.cpp
  src/Network/RemoteDesktop/Rdp/RdpSession.cpp
  src/Network/RemoteDesktop/Rdp/RdpPasswordChange.cpp
  src/Network/RemoteDesktop/Rdp/RdpCodecs.cpp
  src/Network/RemoteDesktop/Rdp/RdpSurfaceCommands.cpp
  src/Network/RemoteDesktop/Rdp/RdpGdi.cpp
  src/Network/RemoteDesktop/Rdp/RdpOrders.cpp
  src/Network/RemoteDesktop/Rdp/RdpGdiPlus.cpp
  src/Network/RemoteDesktop/Rdp/RdpPersistentCache.cpp
  src/Network/RemoteDesktop/Rdp/RdpNsc.cpp
  src/Network/RemoteDesktop/Rdp/RdpRfx.cpp
  src/Network/RemoteDesktop/Rdp/RdpGfx.cpp
  src/Network/RemoteDesktop/Rdp/RdpRail.cpp
  src/Network/RemoteDesktop/Rdp/RdpClearCodec.cpp
  src/Network/RemoteDesktop/Rdp/RdpProgressive.cpp
  src/Network/RemoteDesktop/Rdp/RdpAvc.cpp
  src/Network/RemoteDesktop/Rdp/RdpBulk.cpp
  src/Network/RemoteDesktop/Rdp/RdpLicensing.cpp
  src/Network/RemoteDesktop/Rdp/RdpSecurity.cpp
  src/Network/RemoteDesktop/Rdp/RdpRedirection.cpp
  src/Network/RemoteDesktop/Rdp/RdpAutoReconnect.cpp
  src/Network/RemoteDesktop/Rdp/CredSsp.cpp
  src/Network/Kerberos/Der.cpp
  src/Network/Kerberos/Gss.cpp
  src/Network/Kerberos/KerberosClient.cpp
  src/Network/Kerberos/KerberosCrypto.cpp
  src/Network/Kerberos/KerberosMessages.cpp
  src/Network/Kerberos/KerberosFast.cpp
  src/Network/Kerberos/Kpasswd.cpp
  src/Network/Kerberos/ServerKdcTransport.cpp
  src/Network/RemoteDesktop/Rdp/Rdp8Bulk.cpp
  src/Network/RemoteDesktop/Rdp/RdpChannels.cpp
  src/Network/RemoteDesktop/Rdp/RdpDynamicChannels.cpp
  src/Network/RemoteDesktop/Rdp/RdpMultitransport.cpp
  src/Network/RemoteDesktop/Rdp/RdpUdp.cpp
  src/Network/RemoteDesktop/Rdp/RdpDisplayControl.cpp
  src/Network/RemoteDesktop/Rdp/RdpSound.cpp
  src/Network/RemoteDesktop/Rdp/RdpAudioInput.cpp
  src/Network/RemoteDesktop/Rdp/RdpDevices.cpp
  src/Network/RemoteDesktop/Rdp/RdpXps.cpp
  src/Network/RemoteDesktop/Rdp/RdpSmartCard.cpp
  src/Network/RemoteDesktop/Rdp/RdpDrive.cpp
  src/Network/RemoteDesktop/Rdp/RdpShortNames.cpp
  src/Network/RemoteDesktop/Rdp/RdpSerial.cpp
  src/Network/RemoteDesktop/Vnc/VncSession.cpp
  src/Network/RemoteDesktop/Vnc/VncDecoders.cpp
  src/Network/Smb/SmbConnection.cpp
  src/Network/ServerNetwork.cpp
  src/Network/Smb/SmbFileSystem.cpp
  src/Network/Nfs/RpcClient.cpp
  src/Network/Nfs/NfsFileSystem.cpp
  src/Network/Proxy/ProxyConnector.cpp
  src/Network/Ssh/SshSession.cpp
  src/Network/Ssh/SshKey.cpp
  src/Network/Ssh/SshSecurityKey.cpp
  src/Network/Ssh/SshAgent.cpp
  src/Network/Ssh/Agent/SshAgentSocketServer.cpp
  src/Network/Sftp/SftpFileSystem.cpp
  src/Network/Ftp/FtpFileSystem.cpp
  src/Network/PortMapping/Pcp.cpp
  src/Network/PortMapping/NatPmp.cpp
  src/Network/PortMapping/Upnp.cpp
  src/Network/PortMapping/PortMapper.cpp
  src/Desktop/CredentialsDialog.cpp
  src/Network/Mdns/MdnsMessage.cpp
  src/Network/Snmp/SnmpClient.cpp
  src/Crypto/Crypto.cpp
  src/Crypto/Aead.cpp
  src/Crypto/XChaCha20Poly1305.cpp
  src/Crypto/Blake2s.cpp
  src/Crypto/X25519.cpp
  src/Crypto/X448.cpp
  src/Crypto/Ffdh.cpp
  src/Crypto/Sha3.cpp
  src/Crypto/MlKem.cpp
  src/Crypto/BcryptPbkdf.cpp
  src/Crypto/Kdf.cpp
  src/Crypto/Random.cpp
  src/Crypto/BigInt.cpp
  src/Crypto/Rsa.cpp
  src/Crypto/Ecc.cpp
  src/Crypto/Dsa.cpp
  src/Crypto/X509.cpp
  src/Crypto/Rc4.cpp
  src/Crypto/Pkcs12.cpp
  src/Network/Tls/TlsKeys.cpp
  src/Network/Tls/TlsSocket.cpp
  src/Network/Tls/TlsCertificate.cpp
  src/Network/Tls/TlsClientKey.cpp
  src/Network/Tls/TlsSession.cpp
  src/Network/Tls/Tls13Client.cpp
  src/Network/Tls/DtlsClient.cpp
  src/Network/Quic/QuicCommon.cpp
  src/Network/Quic/QuicCrypto.cpp
  src/Network/Quic/QuicStreams.cpp
  src/Network/Quic/QuicConnection.cpp
  src/Network/Quic/QuicRecovery.cpp
  src/Network/Quic/QuicSend.cpp
  src/Network/Quic/QuicStreamApi.cpp
  src/Network/Quic/Qpack.cpp
  src/Network/Quic/Http3.cpp
  src/Network/NetworkStackSet.cpp
  src/Network/PhysicalRoute.cpp
  src/Network/Udp/UdpSocket.cpp
  src/Network/Ip/RawSocket.cpp
  src/Network/Link/FrameTap.cpp
  src/Network/Udp/UdpManager.cpp
  src/Network/Tcp/TcpSocket.cpp
  src/Network/Tcp/TcpManager.cpp
  src/Network/Tcp/TcpCoalescer.cpp
  src/Network/Dhcp/DhcpClient.cpp
  src/Network/Dhcp/DhcpMessage.cpp
  src/Network/Dns/AddressText.cpp
  src/Network/Dns/DnsMessage.cpp
  src/Network/Dns/DnsResolver.cpp
  src/Network/Dns/DnsServerRules.cpp
  src/Hardware/Clock/TscClock.cpp
  src/AudioDemo.cpp
  src/Audio/Resampler.cpp
  src/Audio/AudioStream.cpp
  src/Audio/AudioMixer.cpp
  src/DBus/Activation.cpp
  src/DBus/Auth.cpp
  src/DBus/Bus.cpp
  src/DBus/BusDriver.cpp
  src/DBus/MachineId.cpp
  src/DBus/Match.cpp
  src/DBus/Message.cpp
  src/DBus/Notifications.cpp
  src/DBus/ProgramActivator.cpp
  src/DBus/SocketServer.cpp
  src/DBus/Wire.cpp
  src/PipeWire/Graph.cpp
  src/PipeWire/NativeServer.cpp
  src/PipeWire/NativeClientNode.cpp
  src/PipeWire/MidiBus.cpp
  src/PipeWire/VideoChannel.cpp
  src/PipeWire/VideoConvert.cpp
  src/PipeWire/VideoDecode.cpp
  src/PipeWire/Loopback.cpp
  src/PipeWire/EchoCanceller.cpp
  src/PipeWire/StreamRestore.cpp
  src/PipeWire/Rtp.cpp
  src/PipeWire/Pipe.cpp
  src/PipeWire/CameraSource.cpp
  src/PipeWire/ScreenSource.cpp
  src/PipeWire/VideoWatcher.cpp
  src/PipeWire/PlaybackStream.cpp
  src/PipeWire/RecordStream.cpp
  src/PipeWire/Pod.cpp
  src/PipeWire/PulseServer.cpp
  src/PipeWire/SocketServer.cpp
  src/PipeWire/Tagstruct.cpp
  src/PipeWire/WindowsAudioService.cpp
  src/Audio/AudioRouter.cpp
  src/Audio/WavFile.cpp
  src/Audio/AudioPlayer.cpp
  src/Audio/CaptureStream.cpp
  src/Audio/AudioCaptureHub.cpp
  src/Hardware/AudioDevice/PlaybackRing.cpp
  src/Hardware/AudioDevice/CaptureRing.cpp
  src/Hardware/AudioDevice/SystemAudioDevices.cpp
  src/Hardware/AudioDevice/Software/SoftwareAudioDevice.cpp
  src/Hardware/AudioDevice/Software/SoftwareAudioCapture.cpp
  src/Hardware/AudioDevice/Intel/IntelHdaAudioDevice.cpp
  src/Hardware/AudioDevice/Intel/Ac97AudioDevice.cpp
  src/Hardware/AudioDevice/Virtio/VirtioSoundDevice.cpp
  src/Hardware/AudioDevice/Usb/UsbAudioDescriptors.cpp
  src/Hardware/AudioDevice/Usb/UsbAudioDevice.cpp
  src/Hardware/Camera/SystemCameras.cpp
  src/Hardware/Camera/Usb/UvcDescriptors.cpp
  src/Hardware/Camera/Usb/UvcMjpeg.cpp
  src/Hardware/Camera/Usb/UvcCamera.cpp
  src/Hardware/NetworkInterface/SystemNetworkInterfaces.cpp
  src/Hardware/NetworkInterface/Virtio/VirtioNetworkInterface.cpp
  src/Hardware/NetworkInterface/AMD/PcnetNetworkInterface.cpp
  src/Hardware/NetworkInterface/VMware/Vmxnet3NetworkInterface.cpp
  src/Hardware/NetworkInterface/Intel/E1000NetworkInterface.cpp
  src/Hardware/NetworkInterface/Intel/E1000eNetworkInterface.cpp
  src/Hardware/NetworkInterface/Intel/IgbNetworkInterface.cpp
  src/Hardware/NetworkInterface/Intel/IntelEthernetRegisters.cpp
  src/Hardware/NetworkInterface/PciNicDevice.cpp
  src/Hardware/NetworkInterface/Realtek/Rtl8139NetworkInterface.cpp
  src/Hardware/NetworkInterface/Realtek/Rtl8169NetworkInterface.cpp
  src/Hardware/NetworkInterface/UEFI/UefiSimpleNetworkInterface.cpp
  src/Hardware/NetworkInterface/Usb/Ax88179NetworkInterface.cpp
  src/Hardware/NetworkInterface/Usb/CdcEthernetInterface.cpp
  src/Hardware/NetworkInterface/Usb/CdcNcm.cpp
  src/Hardware/NetworkInterface/Usb/UsbNetworkCommon.cpp
  src/Hardware/NetworkInterface/Usb/UsbNetworkInterfaces.cpp
  src/Hardware/WirelessInterface/WirelessTypes.cpp
  src/Hardware/WirelessInterface/Software/SoftwareWirelessInterface.cpp
  src/StorageDemo.cpp
  src/Hardware/StorageDevice/StorageDeviceBase.cpp
  src/Hardware/StorageDevice/SystemStorageDevices.cpp
  src/Hardware/StorageDevice/ScheduledStorageDevice.cpp
  src/Hardware/StorageDevice/CachedStorageDevice.cpp
  src/BlockCache/ArcShard.cpp
  src/Hardware/StorageDevice/QueuedStorage.cpp
  src/FileSystem/DiscardBatch.cpp
  src/FileSystem/TrimSchedule.cpp
  src/IoScheduler/IoCost.cpp
  src/IoScheduler/FairQueue.cpp
  src/IoScheduler/LatencyController.cpp
  src/Hardware/StorageDevice/Virtio/VirtioBlockDevice.cpp
  src/Hardware/StorageDevice/Virtio/VirtioScsiDevice.cpp
  src/Hardware/StorageDevice/VMware/PvscsiDevice.cpp
  src/Hardware/StorageDevice/NVMe/NvmeStorageDevice.cpp
  src/Hardware/StorageDevice/Ahci/AhciStorageDevice.cpp
  src/Hardware/StorageDevice/Ide/IdeStorageDevice.cpp
  src/Hardware/StorageDevice/UEFI/UefiBlockStorageDevice.cpp
  src/Hardware/StorageDevice/Usb/UsbMassStorageDevice.cpp
  src/Hardware/StorageDevice/Usb/UasProtocol.cpp
  src/Hardware/StorageDevice/Usb/UasStorageDevice.cpp
  src/Hardware/StorageDevice/Sd/SdCard.cpp
  src/Hardware/StorageDevice/Sd/SdStorageDevice.cpp
  src/Hardware/Bus/Rtsx/RtsxHost.cpp
  src/Hardware/Bus/Rtsx/RtsxDriver.cpp
  src/FileSystemDemo.cpp
  src/SystemFileSystem.cpp
  src/Hardware/StorageDevice/BootPartition.cpp
  src/Install/DiskLayout.cpp
  src/Install/Fat32Format.cpp
  src/Install/DiskInstaller.cpp
  src/Install/EfiBootOption.cpp
  src/SystemInstall.cpp
  src/Hardware/StorageDevice/Partition/PartitionScanner.cpp
  src/AsyncDemo.cpp
  src/Async/Executor.cpp
  src/Stream/StreamStatus.cpp
  src/Stream/Memory/MemoryStream.cpp
  src/Stream/File/FileStream.cpp
  src/Stream/Tcp/TcpStream.cpp
  src/FileSystem/FileSystemTypes.cpp
  src/FileSystem/ChangeWatch.cpp
  src/FileSystem/Ram/RamFileSystem.cpp
  src/FileSystem/Mount/MountTable.cpp
  src/FileSystem/Mount/GraftFileSystem.cpp
  src/FileSystem/Squash/SquashFileSystem.cpp
  src/FileSystem/Dwarfs/DwarfsFileSystem.cpp
  src/FileSystem/Dwarfs/DwarfsMetadata.cpp
  src/FileSystem/Iso/IsoFileSystem.cpp
  src/FileSystem/Fat/FatFileSystem.cpp
  src/FileSystem/Befs/BefsFileSystem.cpp
  src/FileSystem/Ntfs/NtfsFileSystem.cpp
  src/FileSystem/Ntfs/NtfsMount.cpp
  src/FileSystem/Ntfs/NtfsWrite.cpp
  src/FileSystem/Ext/ExtFileSystem.cpp
  src/FileSystem/Ext/ExtWrite.cpp
  src/FileSystem/Ext/ExtJournal.cpp
  src/FileSystem/Ext/ExtExtent.cpp
  src/FileSystem/Ext/ExtXattr.cpp
  src/ConcurrentDemo.cpp
  src/Hardware/NeuralProcessingUnit/Software/SoftwareNeuralProcessingUnit.cpp
  src/Hardware/NeuralProcessingUnit/SystemNeuralProcessingUnit.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuHw.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuFirmware.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuPageTable.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuMmu.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuJsm.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuIpc.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuJobs.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuIrq.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuDevice.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuFirmwareFile.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuExecutor.cpp
  src/Hardware/NeuralProcessingUnit/Intel/IntelNpuAccelerator.cpp
  src/Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.cpp
  src/Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram37xx.cpp
  src/Hardware/NeuralProcessingUnit/Intel/Compiler/VpuProgram40xx.cpp
  src/Hardware/NeuralProcessingUnit/KeptMatrixUnit.cpp
  src/Hardware/NeuralProcessingUnit/NpuFirmwareFile.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaHw.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaMailbox.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaMessages.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaDevice.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaExecutor.cpp
  src/Hardware/NeuralProcessingUnit/AMD/AmdXdnaAccelerator.cpp
  src/Hardware/NeuralProcessingUnit/AMD/Compiler/Aie2pIsa.cpp
  src/Hardware/NeuralProcessingUnit/AMD/Compiler/AieCodeBuilder.cpp
  src/Hardware/NeuralProcessingUnit/AMD/Compiler/AieConfiguration.cpp
  src/Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulArray.cpp
  src/Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulKernel.cpp
  src/Math/FloatMath.cpp
  src/Spreadsheet/BiffFormula.cpp
  src/Spreadsheet/Dbf.cpp
  src/Spreadsheet/Delimited.cpp
  src/Spreadsheet/Dif.cpp
  src/Spreadsheet/Evaluator.cpp
  src/Spreadsheet/ExcelXml.cpp
  src/Spreadsheet/FormatCommon.cpp
  src/Spreadsheet/Formats.cpp
  src/Spreadsheet/Formula.cpp
  src/Spreadsheet/FunctionTable.cpp
  src/Spreadsheet/FunctionsDate.cpp
  src/Spreadsheet/FunctionsFinance.cpp
  src/Spreadsheet/FunctionsLogic.cpp
  src/Spreadsheet/FunctionsLookup.cpp
  src/Spreadsheet/FunctionsMath.cpp
  src/Spreadsheet/FunctionsStatistics.cpp
  src/Spreadsheet/FunctionsText.cpp
  src/Spreadsheet/HtmlTable.cpp
  src/Spreadsheet/Lotus.cpp
  src/Spreadsheet/NumberFormat.cpp
  src/Spreadsheet/Ods.cpp
  src/Spreadsheet/OfficePackage.cpp
  src/Spreadsheet/Reference.cpp
  src/Spreadsheet/Sheet.cpp
  src/Spreadsheet/Sylk.cpp
  src/Spreadsheet/Workbook.cpp
  src/Spreadsheet/Xls.cpp
  src/Spreadsheet/Xlsb.cpp
  src/Spreadsheet/Xlsx.cpp
  src/Database/FloatText.cpp
  src/Database/DatabaseTypes.cpp
  src/Database/NumberText.cpp
  src/Database/TextResultSet.cpp
  src/Database/ConnectionOptions.cpp
  src/Database/DatabaseManager.cpp
  src/Database/Catalog.cpp
  src/Database/SqlScript.cpp
  src/Browser/HtmlDocument.cpp
  src/Browser/Css.cpp
  src/Browser/ColorPanel.cpp
  src/Browser/DatePicker.cpp
  src/Browser/Media.cpp
  src/Browser/Renderer.cpp
  src/Browser/RendererBoxes.cpp
  src/Browser/Page.cpp
  src/Browser/PageFonts.cpp
  src/Browser/DomBindings.cpp
  src/Browser/DomBindingsSurface.cpp
  src/Browser/DomBindingsNode.cpp
  src/Browser/DomBindingsEvents.cpp
  src/Browser/DomBindingsStyle.cpp
  src/Browser/DomBindingsWindow.cpp
  src/Browser/DomBindingsMedia.cpp
  src/Browser/DomBindingsMse.cpp
  src/Browser/DomBindingsRange.cpp
  src/Browser/DomBindingsTracks.cpp
  src/Browser/DomBindingsDash.cpp
  src/Browser/DomBindingsForm.cpp
  src/Browser/DomBindingsNet.cpp
  src/Browser/DomBindingsCrypto.cpp
  src/Browser/DomBindingsWasm.cpp
  src/Browser/DomBindingsGl.cpp
  src/Browser/DomBindingsGpu.cpp
  src/Browser/WebGpuPrelude.cpp
  src/Browser/WebGlPrelude.cpp
  src/WebGl/ShaderMachine.cpp
  src/WebGl/ShaderBuiltins.cpp
  src/WebGl/ShaderLayout.cpp
  src/WebGl/GlslPreprocessor.cpp
  src/WebGl/Glsl.cpp
  src/WebGl/Wgsl.cpp
  src/WebGl/GpuDevice.cpp
  src/WebGl/GpuRender.cpp
  src/WebGl/GpuRaster.cpp
  src/WebGl/Accelerator.cpp
  src/WebGl/TgsiTranslator.cpp
  src/WebGl/GlAccel.cpp
  src/WebGl/AccelConformance.cpp
  src/WebGl/GpuAccel.cpp
  src/WebGl/GlContext.cpp
  src/WebGl/GlProgram.cpp
  src/WebGl/GlTexture.cpp
  src/WebGl/GlCompressed.cpp
  src/WebGl/GpuSampler.cpp
  src/WebGl/GlSamplerHost.cpp
  src/WebGl/GlDraw.cpp
  src/WebGl/GlStages.cpp
  src/WebGl/DxbcTranslator.cpp
  src/OpenGl/FixedFunction.cpp
  src/OpenGl/GlApiBuffer.cpp
  src/OpenGl/GlApiCore.cpp
  src/OpenGl/GlApiDraw.cpp
  src/OpenGl/GlApiFixed.cpp
  src/OpenGl/GlApiGet.cpp
  src/OpenGl/GlApiImmediate.cpp
  src/OpenGl/GlApiMisc.cpp
  src/OpenGl/GlApiPacked.cpp
  src/OpenGl/GlApiPixels.cpp
  src/OpenGl/GlApiProgram.cpp
  src/OpenGl/GlApiResource.cpp
  src/OpenGl/GlApiTexture.cpp
  src/OpenGl/GlService.cpp
  src/OpenGl/GlSurface.cpp
  src/OpenGl/GlslDesktop.cpp
  src/OpenGl/WindowsGl.cpp
  src/OpenGl/generated/GlApiVariants.cpp
  src/Browser/DomBindingsServiceWorker.cpp
  src/Browser/DomBindingsRtc.cpp
  src/Browser/CacheStore.cpp
  src/Browser/ServiceWorker.cpp
  src/Browser/WebPush.cpp
  src/Rtc/Dtls.cpp
  src/Rtc/Ice.cpp
  src/Rtc/PeerConnection.cpp
  src/Rtc/Rtp.cpp
  src/Rtc/RtcService.cpp
  src/Rtc/Sctp.cpp
  src/Rtc/Sdp.cpp
  src/Rtc/Srtp.cpp
  src/Browser/StackRtcNetwork.cpp
  src/Rtc/Stun.cpp
  src/Browser/ServiceWorkerPrelude.cpp
  src/Wasm/WasmDecode.cpp
  src/Wasm/WasmRun.cpp
  src/Wasm/WasmSimd.cpp
  src/Wasm/WasmJit.cpp
  src/Browser/WebPrelude.cpp
  src/Browser/WebUrl.cpp
  src/Browser/CookieJar.cpp
  src/Browser/PublicSuffix.cpp
  src/Browser/Fetcher.cpp
  src/Browser/PageHub.cpp
  src/Browser/ResourcePrefetcher.cpp
  src/Browser/SessionHistory.cpp
  src/Browser/Canvas.cpp
  src/Browser/CanvasText.cpp
  src/Browser/Objects.cpp
  src/Browser/DrawingParts.cpp
  src/Browser/MseClip.cpp
  src/Browser/Svg.cpp
  src/Browser/SvgMotion.cpp
  src/Browser/SvgFilter.cpp
  src/Dom/Dom.cpp
  src/Dom/LiveRanges.cpp
  src/Dom/Selector.cpp
  src/Dom/Form.cpp
  src/Dom/Directionality.cpp
  src/Dom/Entities.cpp
  src/Dom/LegacyEncodings.cpp
  src/Dom/HtmlBuilder.cpp
  src/Regex/Regex.cpp
  src/Proofing/ProofingTypes.cpp
  src/Proofing/TextScanner.cpp
  src/Proofing/WordGraph.cpp
  src/Proofing/UserDictionary.cpp
  src/Proofing/Proofreader.cpp
  src/Proofing/ProofingService.cpp
  src/WordProcessor/Document.cpp
  src/WordProcessor/Rtf.cpp
  src/WordProcessor/FormatCommon.cpp
  src/WordProcessor/Formats.cpp
  src/WordProcessor/Docx.cpp
  src/WordProcessor/Doc.cpp
  src/WordProcessor/Odt.cpp
  src/WordProcessor/Html.cpp
  src/WordProcessor/Markdown.cpp
  src/WordProcessor/Works.cpp
  src/Bible/BookNames.cpp
  src/Bible/Download.cpp
  src/Bible/Library.cpp
  src/Bible/Markup.cpp
  src/Bible/Module.cpp
  src/Bible/Search.cpp
  src/Bible/Sword.cpp
  src/WordProcessor/Bidi.cpp
  src/WordProcessor/DocumentLayout.cpp
  src/WordProcessor/FontMeasurer.cpp
  src/WordProcessor/PagePainter.cpp
  src/WordProcessor/PdfExport.cpp
  src/Document/Pdf/PdfPages.cpp
  src/Document/Pdf/PdfWriter.cpp
  src/Document/Pdf/Reader/CMap.cpp
  src/Document/Pdf/Reader/CMapData.cpp
  src/Document/Pdf/Reader/CffFont.cpp
  src/Document/Pdf/Reader/FaxDecoder.cpp
  src/Document/Pdf/Reader/FontNameData.cpp
  src/Document/Pdf/Reader/FontNames.cpp
  src/Document/Pdf/Reader/Jbig2Decoder.cpp
  src/Document/Pdf/Reader/Jpeg2000Decoder.cpp
  src/Document/Pdf/Reader/PageText.cpp
  src/Document/Pdf/Reader/PdfCanvas.cpp
  src/Document/Pdf/Reader/PdfColor.cpp
  src/Document/Pdf/Reader/PdfContent.cpp
  src/Document/Pdf/Reader/PdfCrypt.cpp
  src/Document/Pdf/Reader/PdfDocument.cpp
  src/Document/Pdf/Reader/PdfFile.cpp
  src/Document/Pdf/Reader/PdfFilters.cpp
  src/Document/Pdf/Reader/PdfFont.cpp
  src/Document/Pdf/Reader/PdfFunction.cpp
  src/Document/Pdf/Reader/PdfImage.cpp
  src/Document/Pdf/Reader/PdfObject.cpp
  src/Document/Pdf/Reader/PdfShading.cpp
  src/Document/Pdf/Reader/PdfText.cpp
  src/Document/Pdf/Reader/Type1Font.cpp
  src/Document/Pdf/TrueTypeSubset.cpp
  src/Presentation/Deck.cpp
  src/Presentation/SlidePainter.cpp
  src/Presentation/Xml.cpp
  src/Presentation/Pptx.cpp
  src/VideoEditor/Project.cpp
  src/VideoEditor/Media.cpp
  src/VideoEditor/Render.cpp
  src/VideoEditor/Export.cpp
  src/VideoEditor/Kdenlive.cpp
  src/AudioEditor/Document.cpp
  src/Model3D/Mesh.cpp
  src/Model3D/Scene.cpp
  src/Model3D/Formats.cpp
  src/Model3D/Stl.cpp
  src/Model3D/Ply.cpp
  src/Model3D/Gltf.cpp
  src/Model3D/Collada.cpp
  src/Model3D/X3d.cpp
  src/Model3D/ThreeMf.cpp
  src/Document/Xps/XpsColor.cpp
  src/Document/Xps/XpsImage.cpp
  src/Document/Xps/XpsPackage.cpp
  src/Document/Xps/XpsEasyPrint.cpp
  src/Document/Xps/XpsPrint.cpp
  src/Document/Xps/XpsPrintDriver.cpp
  src/Document/Xps/XpsPrintTicket.cpp
  src/Document/Xps/XpsRaster.cpp
  src/Document/Xps/XpsRenderer.cpp
  src/Document/Xps/XpsXml.cpp
  src/Proofing/English/EnglishUsWords.cpp
  src/Proofing/English/EnglishLexicon.cpp
  src/Proofing/English/EnglishSpellChecker.cpp
  src/Proofing/English/EnglishGrammarChecker.cpp
  src/Script/Number.cpp
  src/Script/Parser.cpp
  src/Script/Compiler.cpp
  src/Script/Vm.cpp
  src/Script/VmJit.cpp
  src/Script/Builtins.cpp
  src/Script/RegExp.cpp
  src/Script/TypedArray.cpp
  src/Script/Stdlib.cpp
  src/Script/Engine.cpp
  src/Browser/PageLayout.cpp
  src/Layout/BoxBuilder.cpp
  src/Layout/Layout.cpp
  src/Layout/Inline.cpp
  src/Layout/InlineBidi.cpp
  src/Layout/Intrinsic.cpp
  src/Layout/Positioned.cpp
  src/Layout/FontMeasurer.cpp
  src/Layout/Flex.cpp
  src/Layout/Grid.cpp
  src/Layout/Table.cpp
  src/Layout/TableFixup.cpp
  src/Layout/Multicol.cpp
  src/Paint/PaintBuilder.cpp
  src/Paint/ControlText.cpp
  src/Paint/Scrolling.cpp
  src/Paint/DisplayPainter.cpp
  src/Paint/HitTest.cpp
  src/Paint/DisplayZoom.cpp
  src/Paint/Raster.cpp
  src/Paint/Gradients.cpp
  src/Paint/PainterEffects.cpp
  src/Browser/Url.cpp
  src/Browser/HttpPageLoader.cpp
  src/Network/Tls/CaBundle.cpp
  src/Network/Tls/CaBundle.S
  src/Graphics/Metafile/Canvas.cpp
  src/Graphics/Metafile/Effects.cpp
  src/Graphics/Metafile/Emf.cpp
  src/Graphics/Metafile/EmfPlusObjects.cpp
  src/Graphics/Metafile/EmfPlusPlayer.cpp
  src/Graphics/Metafile/Gdi.cpp
  src/Graphics/Metafile/Paint.cpp
  src/Graphics/Metafile/Raster.cpp
  src/Graphics/Metafile/Stroke.cpp
  src/Graphics/Metafile/Text.cpp
  src/Graphics/Metafile/Wmf.cpp
  src/Graphics/Logo/Logo.cpp
  src/Graphics/Logo/LogoData.cpp
  src/Graphics/Logo/Logo.S
  src/Database/SqlText.cpp
  src/Database/Local/LocalCatalog.cpp
  src/Database/Local/LocalSql.cpp
  src/Database/Local/LocalDatabase.cpp
  src/Database/Local/SystemSettings.cpp
  src/Database/Net/NetworkTransport.cpp
  src/Database/Net/TdsHandshakeSocket.cpp
  src/Database/Postgres/PostgresAuth.cpp
  src/Database/Postgres/PostgresConnection.cpp
  src/Database/Postgres/PostgresCatalog.cpp
  src/Database/Postgres/PostgresDriver.cpp
  src/Database/MySql/MySqlAuth.cpp
  src/Database/MySql/MySqlCatalog.cpp
  src/Database/MySql/MySqlConnection.cpp
  src/Database/MySql/MySqlDriver.cpp
  src/Database/MySql/MySqlEd25519.cpp
  src/Database/MySql/MySqlText.cpp
  src/Database/MySql/MySqlValue.cpp
  src/Database/Redis/RedisConnection.cpp
  src/Database/Redis/RedisDriver.cpp
  src/Database/Redis/RedisProtocol.cpp
  src/Database/Redis/RedisShape.cpp
  src/Database/Redis/RedisText.cpp
  src/Database/Mongo/Bson.cpp
  src/Database/Mongo/MongoAuth.cpp
  src/Database/Mongo/MongoCatalog.cpp
  src/Database/Mongo/MongoCommands.cpp
  src/Database/Mongo/MongoConnection.cpp
  src/Database/Mongo/MongoDriver.cpp
  src/Database/Mongo/MongoScript.cpp
  src/Database/Mongo/MongoTable.cpp
  src/Database/Sqlite/Aggregate.cpp
  src/Database/Sqlite/Alter.cpp
  src/Database/Sqlite/BTree.cpp
  src/Database/Sqlite/Change.cpp
  src/Database/Sqlite/ChangePlan.cpp
  src/Database/Sqlite/Check.cpp
  src/Database/Sqlite/Common.cpp
  src/Database/Sqlite/CoreFunctions.cpp
  src/Database/Sqlite/Cursor.cpp
  src/Database/Sqlite/DateFunctions.cpp
  src/Database/Sqlite/Define.cpp
  src/Database/Sqlite/Engine.cpp
  src/Database/Sqlite/Eval.cpp
  src/Database/Sqlite/ForeignKeys.cpp
  src/Database/Sqlite/Format.cpp
  src/Database/Sqlite/Json.cpp
  src/Database/Sqlite/JsonFunctions.cpp
  src/Database/Sqlite/Maintenance.cpp
  src/Database/Sqlite/MathFunctions.cpp
  src/Database/Sqlite/Numeric.cpp
  src/Database/Sqlite/Pager.cpp
  src/Database/Sqlite/Parser.cpp
  src/Database/Sqlite/ParserStatements.cpp
  src/Database/Sqlite/Planner.cpp
  src/Database/Sqlite/Pragma.cpp
  src/Database/Sqlite/Record.cpp
  src/Database/Sqlite/Resolver.cpp
  src/Database/Sqlite/RowStore.cpp
  src/Database/Sqlite/Schema.cpp
  src/Database/Sqlite/SelectRun.cpp
  src/Database/Sqlite/SharedFile.cpp
  src/Database/Sqlite/SqliteCatalog.cpp
  src/Database/Sqlite/SqliteConnection.cpp
  src/Database/Sqlite/SqliteDriver.cpp
  src/Database/Sqlite/Token.cpp
  src/Database/Sqlite/Value.cpp
  src/Database/Sqlite/Window.cpp
  src/Database/Oracle/OracleAnswer.cpp
  src/Database/Oracle/OracleCatalog.cpp
  src/Database/Oracle/OracleConnection.cpp
  src/Database/Oracle/OracleDriver.cpp
  src/Database/Oracle/OracleJson.cpp
  src/Database/Oracle/OracleLob.cpp
  src/Database/Oracle/OracleLogin.cpp
  src/Database/Oracle/OracleText.cpp
  src/Database/Oracle/OracleValues.cpp
  src/Database/Oracle/TnsChannel.cpp
  src/Database/Db2/Db2Catalog.cpp
  src/Database/Db2/Db2Connection.cpp
  src/Database/Db2/Db2Driver.cpp
  src/Database/Db2/Db2Login.cpp
  src/Database/Db2/Db2Messages.cpp
  src/Database/Db2/DrdaAnswer.cpp
  src/Database/Db2/DrdaChannel.cpp
  src/Database/Db2/DrdaNumbers.cpp
  src/Database/Db2/DrdaRows.cpp
  src/Database/Db2/DrdaSecurity.cpp
  src/Database/Db2/DrdaText.cpp
  src/Database/SqlServer/SqlServerCatalog.cpp
  src/Database/SqlServer/SqlServerConnection.cpp
  src/Database/SqlServer/SqlServerDriver.cpp
  src/Database/SqlServer/SqlServerLogin.cpp
  src/Database/SqlServer/TdsAnswer.cpp
  src/Database/SqlServer/TdsChannel.cpp
  src/Database/SqlServer/TdsText.cpp
  src/Database/SqlServer/TdsTypes.cpp
  src/Database/SqlServer/WindowsSignIn.cpp
  src/Math/Vector.hpp
  src/Math/Matrix.hpp
  src/Hardware/Bus/Pci/LegacyPciBus.cpp
  src/Hardware/Bus/Pcie/EcamPcieBus.cpp
  src/Hardware/Bus/Pci/FirmwareDriverDetach.cpp
  src/Hardware/Bus/Usb/UsbBus.cpp
  src/Hardware/Bus/Usb/Hub/UsbHubDescriptors.cpp
  src/Hardware/Bus/Usb/Hub/UsbHubTree.cpp
  src/Hardware/Bus/Usb/Xhci/XhciController.cpp
  src/Hardware/Bus/Usb/Ehci/EhciController.cpp
  src/Hardware/Bus/Usb/Legacy/LegacyHostController.cpp
  src/Hardware/Bus/Usb/Uhci/UhciController.cpp
  src/Hardware/Bus/Usb/Ohci/OhciController.cpp
  src/Hardware/Bus/Usb/Xhci/XhciRing.cpp
  src/Hardware/Bus/SystemPciBus.cpp
  src/Hardware/GraphicsProcessingUnit/Font8x16.cpp
  src/Font/CffOutlines.cpp
  src/Font/TrueType.cpp
  src/Font/Woff2Decode.cpp
  src/Font/WoffDecode.cpp
  src/Font/GlyphRaster.cpp
  src/Font/GlyphCache.cpp
  src/Font/FontSet.cpp
  src/Font/WebFonts.cpp
  src/Font/FontFiles.cpp
  src/Font/Shaper.cpp
  src/Font/SystemFontService.cpp
  src/Font/FontDataSans.cpp
  src/Font/FontDataSerif.cpp
  src/Font/FontDataMono.cpp
  src/Font/FontDataFallback.cpp
  src/Font/FontDataScripture.cpp
  src/Font/FontDataSymbols.cpp
  src/Font/FontDataArabic.cpp
  src/Font/Bidi.cpp
  src/Font/OpenTypeLayout.cpp
  src/Font/Variations.cpp
  src/Font/FontFeatures.cpp
  src/Font/ComplexShaper.cpp
  src/Hardware/GraphicsProcessingUnit/FramebufferGpu.cpp
  src/Hardware/GraphicsProcessingUnit/SystemGpu.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuTopology.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuPowerPolicy.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuManager.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuHotplug.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/Acpi/AmdAtpx.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/Acpi/GpuAcpiNamespace.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/Acpi/GpuAcpiPower.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/AppleGmux.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/AppleGmuxPorts.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuMuxSwitch.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/PcieLink.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuPool.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuNativeDrivers.cpp
  src/Hardware/GraphicsProcessingUnit/Multi/GpuProbes.cpp
  src/Hardware/GraphicsProcessingUnit/UEFI/UefiGopGpu.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGpuGenerations.cpp
  src/Hardware/Platform/AMD/AmdRyzenPlatform.cpp
  src/Hardware/Chipset/IChipset.cpp
  src/Hardware/Chipset/SystemChipset.cpp
  src/Hardware/Chipset/Smbus/SmbusHost.cpp
  src/Hardware/Chipset/Smbus/SmbusIoPorts.cpp
  src/Hardware/Chipset/Smbus/Spd.cpp
  src/Hardware/Chipset/Intel/IntelPch.cpp
  src/Hardware/Chipset/Intel/IntelGpioLayouts.cpp
  src/Hardware/Chipset/Intel/IntelPchThermal.cpp
  src/Hardware/Chipset/Intel/IntelTcoWatchdog.cpp
  src/Hardware/Chipset/AMD/AmdNodes.cpp
  src/Hardware/Chipset/Intel/IntelPchChipset.cpp
  src/Hardware/Chipset/AMD/AmdChipsets.cpp
  src/Hardware/Chipset/AMD/AmdFchChipset.cpp
  src/Hardware/HardwareMonitor/PortIo.cpp
  src/Hardware/HardwareMonitor/SuperIo.cpp
  src/Hardware/HardwareMonitor/NuvotonNct67xx.cpp
  src/Hardware/HardwareMonitor/NuvotonNct668x.cpp
  src/Hardware/HardwareMonitor/Ite87xx.cpp
  src/Hardware/HardwareMonitor/FintekF718xx.cpp
  src/Hardware/HardwareMonitor/HardwareMonitorSet.cpp
  src/Hardware/HardwareMonitor/SystemHardwareMonitor.cpp
  src/Hardware/EmbeddedController/ChromeEc/ChromeEcTransport.cpp
  src/Hardware/EmbeddedController/ChromeEc/ChromeEc.cpp
  src/Hardware/EmbeddedController/ChromeEc/FrameworkEc.cpp
  src/Hardware/EmbeddedController/ChromeEc/ChromeEcDevices.cpp
  src/Hardware/EmbeddedController/ChromeEc/ChromeEcStack.cpp
  src/Hardware/EmbeddedController/ChromeEc/SystemChromeEc.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGpu.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdDcn1.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdScanout.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdSecondaryGpu.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdDce12.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaGpuGenerations.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaGpu.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaSecondaryGpu.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/NvidiaNative.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvFb.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvMmu.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBar.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvInstmem.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvFifo.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvCe.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplay.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDisplayMode.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvPanelPower.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvRegisters.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvChip.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvGpio.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvI2c.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvAux.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvI2cEdid.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvTherm.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvClk.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBios.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBiosDp.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBiosShadow.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvDevinit.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBoardInitHooks.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvInitScript.cpp
  src/Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvPll.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelGpuGenerations.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelGpuProbe.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelGpu.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelDisplay.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelSecondaryGpu.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelDg2Display.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelSnpsPhy.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelScanout.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelGtt.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelLrc.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelExeclist.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelForcewake.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelVcsDriver.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelRenderCommands.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelGen9Setup.cpp
  src/Hardware/GraphicsProcessingUnit/Intel/IntelRenderBatch.cpp
  src/Graphics/Graphics3D/IntelGen9/Gen9GraphicsDevice.cpp
  src/Graphics/Graphics3D/IntelGen9/IntelRenderStack.cpp
  src/Graphics/Graphics3D/Vega/VegaGraphicsDevice.cpp
  src/Graphics/Graphics3D/Gfx11/Gfx11GraphicsDevice.cpp
  src/Graphics/Graphics3D/Gfx11/Gfx11Program.cpp
  src/Graphics/Graphics3D/Gfx11/Gfx11DrawOffload.cpp
  src/Hardware/GraphicsProcessingUnit/QEMU/QemuStdVgaGpu.cpp
  src/Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu.cpp
  src/Graphics/VirtGpu/VirtGpuSession.cpp
  src/Hardware/GraphicsProcessingUnit/VMware/VmwareSvgaGpu.cpp
  src/Graphics/Graphics2D/ScaledRenderer2D.cpp
  src/Graphics/Graphics2D/MultiScaleRenderer2D.cpp
  src/Graphics/Graphics2D/CellTextFace.cpp
  src/Graphics/Graphics2D/Software/SoftwareRenderer2D.cpp
  src/Graphics/Graphics2D/Device/DeviceRenderer2D.cpp
  src/Graphics/Graphics3D/BuiltinShaders.cpp
  src/Graphics/Graphics3D/DxgAccelerator.cpp
  src/Graphics/Graphics3D/Virgl/VirglDevice.cpp
  src/Graphics/Graphics3D/Venus/KernelVulkan.c
  src/Graphics/Graphics3D/Venus/KernelVulkanOs.cpp
  src/Graphics/Graphics3D/Venus/VenusContext.cpp
  src/Graphics/Graphics3D/Venus/VenusDevice.cpp
  src/Graphics/Graphics3D/Venus/VenusPipeline.cpp
  src/Graphics/Graphics3D/Venus/VenusSubmit.cpp
  src/Graphics/Graphics3D/Venus/TgsiText.cpp
  src/Graphics/Graphics3D/Venus/TgsiSpirv.cpp
  src/Graphics/Graphics3D/Venus/Spirv.cpp
  src/Graphics/Graphics3D/Svga/SvgaDevice.cpp
  src/Graphics/RenderNode.cpp
  src/Graphics/RenderNodeAccel.cpp
  src/Graphics/Renderer2DSlot.cpp
  src/Graphics/GraphicsPool.cpp
  src/Graphics/SystemDxg.cpp
  src/Kernel/Dxgkrnl/VidMm.cpp
  src/Kernel/Dxgkrnl/D3d12.cpp
  src/Kernel/Dxgkrnl/DxilBitcode.cpp
  src/Kernel/Dxgkrnl/DxilTranslate.cpp
  src/Kernel/Dxgkrnl/D3d9Shader.cpp
  src/Kernel/Dxgkrnl/D3d9Tgsi.cpp
  src/Kernel/Dxgkrnl/D3d9Dxbc.cpp
  src/Kernel/Dxgkrnl/D3d9Ps1.cpp
  src/Kernel/Dxgkrnl/SelfTest.cpp
  src/Kernel/Dxgkrnl/Conformance.cpp
  src/Kernel/Dxgkrnl/VideoEncode.cpp
  src/Kernel/Dxgkrnl/VideoEncodeHevc.cpp
  src/Kernel/Dxgkrnl/VideoEncodeAv1.cpp
  src/Kernel/Dxgkrnl/VideoEncodePlanes.cpp
  src/Kernel/Dxgkrnl/D3d9Devices.cpp
  src/Kernel/Dxgkrnl/D3d9Emit.cpp
  src/Kernel/Dxgkrnl/Adapter.cpp
  src/Kernel/Dxgkrnl/DxgKernel.cpp
  src/Graphics/SystemGraphics.cpp
  src/BootLog.cpp
  src/Desktop/Desktop.cpp
  src/Desktop/InstalledApps.cpp
  src/Desktop/DesktopSurface.cpp
  src/Desktop/FileExplorer.cpp
  src/Desktop/DisplaySettings.cpp
  src/Desktop/MonitorMap.cpp
  src/Desktop/FileTransfer.cpp
  src/Desktop/Shell.cpp
  src/Desktop/Terminal.cpp
  src/Desktop/Calculator.cpp
  src/Desktop/SystemInstaller.cpp
  src/Desktop/VideoViewer.cpp
  src/Desktop/Calendar.cpp
  src/Desktop/CalendarStore.cpp
  src/Desktop/Todo.cpp
  src/Desktop/Email.cpp
  src/Desktop/EmailAccountDialog.cpp
  src/Desktop/EmailStore.cpp
  src/Network/Mail/MailTransport.cpp
  src/Desktop/TransferClient.cpp
  src/Desktop/RemoteDesktop.cpp
  src/Desktop/RemoteApps.cpp
  src/Desktop/RemotePrintDialog.cpp
  src/Desktop/RemoteProgramDialog.cpp
  src/Desktop/RemoteDesktopSettings.cpp
  src/Desktop/RemoteScreenScaler.cpp
  src/Desktop/TransferDialogs.cpp
  src/Desktop/TransferEngine.cpp
  src/Desktop/TransferSites.cpp
  src/Desktop/SiteManager.cpp
  src/Desktop/VpnTrayIcon.cpp
  src/Desktop/BatteryStatus.cpp
  src/Desktop/BatteryTrayIcon.cpp
  src/Desktop/BatterySettings.cpp
  src/Desktop/VpnFields.cpp
  src/Desktop/VpnProfileDialog.cpp
  src/Desktop/VpnConnections.cpp
  src/Desktop/AppManager.cpp
  src/Desktop/AssistantApplications.cpp
  src/Desktop/AssistantQuestion.cpp
  src/Desktop/AssistantWindow.cpp
  src/Desktop/ComfyWorkflowDiagram.cpp
  src/Desktop/ComfyWorkflowEditor.cpp
  src/Desktop/BibleReader.cpp
  src/Desktop/ChatView.cpp
  src/Desktop/MapAreaDialog.cpp
  src/Desktop/ClassesPanel.cpp
  src/Desktop/EducationWindow.cpp
  src/Desktop/KnowledgeWindow.cpp
  src/Education/Catalog.cpp
  src/Education/ClassService.cpp
  src/Education/Classroom.cpp
  src/Education/Channel.cpp
  src/Education/CoursePages.cpp
  src/Education/CourseService.cpp
  src/Education/CourseStore.cpp
  src/Education/Learners.cpp
  src/Education/H5p.cpp
  src/Education/PageText.cpp
  src/Knowledge/ArchivePages.cpp
  src/Knowledge/Book.cpp
  src/Knowledge/CompressedLength.cpp
  src/Knowledge/DrugLabels.cpp
  src/Knowledge/KnowledgeCatalog.cpp
  src/Knowledge/KnowledgeDownload.cpp
  src/Knowledge/KnowledgeSearch.cpp
  src/Knowledge/KnowledgeService.cpp
  src/Knowledge/KnowledgeStore.cpp
  src/Knowledge/LabelDownload.cpp
  src/Knowledge/LabelLibrary.cpp
  src/Knowledge/SearchText.cpp
  src/Knowledge/Stemmers.cpp
  src/Knowledge/XapianIndex.cpp
  src/Knowledge/XapianWriter.cpp
  src/Knowledge/ZimArchive.cpp
  src/Knowledge/ZimWriter.cpp
  src/Desktop/MapsWindow.cpp
  src/Maps/Coverage.cpp
  src/Maps/MapArchive.cpp
  src/Maps/MapCatalog.cpp
  src/Maps/MapDownload.cpp
  src/Maps/MapExtract.cpp
  src/Maps/MapPainter.cpp
  src/Maps/MapService.cpp
  src/Maps/MapSet.cpp
  src/Maps/MapStore.cpp
  src/Maps/MapStyle.cpp
  src/Maps/MapText.cpp
  src/Maps/PlaceSearch.cpp
  src/Maps/TileMath.cpp
  src/Maps/VectorTile.cpp
  src/SystemAssistant.cpp
  src/Ai/Assistant.cpp
  src/Ai/Chat.cpp
  src/Ai/ChatStore.cpp
  src/Ai/ComfyUI.cpp
  src/Ai/ComfyUIService.cpp
  src/Ai/Compute.cpp
  src/Ai/CpuTensorDevice.cpp
  src/Ai/Engine.cpp
  src/Ai/Gguf.cpp
  src/Ai/GpuShaders.cpp
  src/Ai/GpuTensorDevice.cpp
  src/Ai/HttpModelNetwork.cpp
  src/Ai/ModelCatalog.cpp
  src/Ai/ModelDownload.cpp
  src/Ai/ModelName.cpp
  src/Ai/ModelShape.cpp
  src/Ai/ModelStore.cpp
  src/Ai/NpuTensorDevice.cpp
  src/Ai/Sampler.cpp
  src/Ai/Template.cpp
  src/Ai/TensorType.cpp
  src/Ai/IqBlocks.cpp
  src/Ai/MediaEncoder.cpp
  src/Ai/MediaInput.cpp
  src/Ai/Tokenizer.cpp
  src/Ai/Tools.cpp
  src/Ai/Value.cpp
  src/Ai/VectorMath.cpp
  src/Ai/VectorMathAvx2.cpp
  src/Ai/WeightStore.cpp
  src/Ai/WorkerPool.cpp
  src/Desktop/AppMan/AppManCatalog.cpp
  src/Desktop/AppMan/AppManInstaller.cpp
  src/Desktop/AppMan/InstallFiles.cpp
  src/Desktop/AppMan/SqliteReader.cpp
  src/Desktop/AppMan/WingetCatalog.cpp
  src/Desktop/AppMan/WingetInstaller.cpp
  src/Desktop/AppMan/Yaml.cpp
  src/Desktop/AppMan/HttpNetwork.cpp
  src/Desktop/AppMan/KernelSetupHost.cpp
  src/Msi/MsiDatabase.cpp
  src/Msi/MsiExpression.cpp
  src/Msi/MsiInstaller.cpp
  src/Desktop/TodoStore.cpp
  src/Desktop/FileProperties.cpp
  src/Desktop/CopyProgressDialog.cpp
  src/Desktop/DirectoryListing.cpp
  src/Desktop/Playlist.cpp
  src/Desktop/FileDialog.cpp
  src/Desktop/ColorDialog.cpp
  src/Desktop/PrintDialog.cpp
  src/Desktop/PrintPreview.cpp
  src/SystemPrintService.cpp
  src/Gui/Controls/SpinBox.cpp
  src/Gui/Controls/ColorSpectrum.cpp
  src/Desktop/ComputerManager.cpp
  src/Desktop/HardwareInventory.cpp
  src/Desktop/Preferences.cpp
  src/Desktop/Notepad.cpp
  src/Desktop/Spreadsheet.cpp
  src/Desktop/WordProcessor.cpp
  src/Desktop/PdfViewer.cpp
  src/Desktop/Presenter.cpp
  src/Desktop/VideoEditor.cpp
  src/Desktop/VideoEditorDialogs.cpp
  src/Desktop/AudioEditor.cpp
  src/Desktop/AudioEditorDialogs.cpp
  src/Desktop/DatabaseConnectionDialog.cpp
  src/Desktop/DatabaseNavigator.cpp
  src/Desktop/DatabaseQuery.cpp
  src/Desktop/DatabaseQueryPage.cpp
  src/Desktop/DatabaseSources.cpp
  src/Desktop/WebBrowser.cpp
  src/Desktop/PageFindBar.cpp
  src/Desktop/WebNotifications.cpp
  src/Desktop/ThunderboltPrompts.cpp
  src/Desktop/WebAudio.cpp
  src/Desktop/PictureInPicture.cpp
  src/Desktop/Win32Windows.cpp
  src/Desktop/BrowserStore.cpp
  src/Desktop/BrowserSelfTest.cpp
  src/Desktop/SessionStore.cpp
  src/Desktop/DesktopSession.cpp
  src/Desktop/NotificationLog.cpp
  src/Desktop/Paint.cpp
  src/Desktop/ModelEditor.cpp
  src/Desktop/MediaPlayer.cpp
  src/Desktop/Graphics3DTest.cpp
  src/Desktop/CubeRenderer.cpp
  src/Desktop/CubeSpirv.cpp
  src/Desktop/CubeSpirvTranslator.c
  src/Desktop/GlCubeRenderer.cpp
  src/SystemMonitor.cpp
  src/SystemBattery.cpp
  src/SystemInventory.cpp
  src/SystemDeviceDetails.cpp
  src/SystemNetworkDetails.cpp
  src/SystemWirelessDetails.cpp
  src/SystemBluetoothDetails.cpp
  src/Desktop/BluetoothProperties.cpp
  src/Desktop/NetworkProperties.cpp
  src/Desktop/DeviceProperties.cpp
  src/Desktop/WirelessProperties.cpp
  src/Gui/Controls/MenuButton.cpp
  src/GraphicsDemo.cpp
  src/GuiDemo.cpp
  src/Gui/Painter.cpp
  src/Gui/Control.cpp
  src/Gui/Window.cpp
  src/Gui/RenderLoop.cpp
  src/Gui/InputPump.cpp
  src/Gui/Controls/Panel.cpp
  src/Gui/Controls/Label.cpp
  src/Gui/Controls/Paragraph.cpp
  src/Gui/Controls/ProgressBar.cpp
  src/Gui/Controls/TerminalView.cpp
  src/Gui/Controls/TreeView.cpp
  src/Gui/Controls/SplitView.cpp
  src/Gui/Controls/Button.cpp
  src/Gui/Controls/TextBox.cpp
  src/Gui/Controls/DropDown.cpp
  src/Gui/Controls/Slider.cpp
  src/Gui/Controls/Knob.cpp
  src/Gui/Controls/LevelMeter.cpp
  src/Gui/Controls/PieChart.cpp
  src/Gui/Controls/BarChart.cpp
  src/Gui/Controls/HeatMap.cpp
  src/Gui/Controls/WordCloud.cpp
  src/Gui/Controls/Tooltip.cpp
  src/Gui/Controls/ToastCenter.cpp
  src/Gui/Controls/CheckBox.cpp
  src/Gui/Controls/RadioButton.cpp
  src/Gui/Controls/Toggle.cpp
  src/Gui/Controls/ToolButton.cpp
  src/Gui/Controls/DocumentView.cpp
  src/Gui/Controls/SlideView.cpp
  src/Gui/Controls/SlideList.cpp
  src/Gui/Controls/SlideShowView.cpp
  src/Gui/Controls/TimelineView.cpp
  src/Gui/Controls/VideoMonitor.cpp
  src/Gui/Controls/WaveformView.cpp
  src/Gui/Controls/ColorPicker.cpp
  src/Gui/Controls/DatePicker.cpp
  src/Gui/Controls/ScrollBar.cpp
  src/Gui/Controls/ReadingView.cpp
  src/Gui/Controls/ScrollPanel.cpp
  src/Gui/Controls/GridModel.cpp
  src/Gui/Controls/DataGrid.cpp
  src/Gui/Controls/ListView.cpp
  src/Gui/Controls/ContextMenu.cpp
  src/Gui/Controls/ToolStrip.cpp
  src/Gui/Controls/ColorPalette.cpp
  src/Gui/Controls/DrawingCanvas.cpp
  src/Gui/Controls/Viewport3D.cpp
  src/Gui/Controls/TabControl.cpp
  src/Gui/Controls/Accordion.cpp
  src/Gui/Controls/Pagination.cpp
  src/Gui/Controls/Carousel.cpp
  src/Gui/Controls/BreadcrumbBar.cpp
  src/Gui/Controls/SpreadsheetGrid.cpp
  src/Gui/Controls/PageView.cpp
  src/Gui/Controls/PageText.cpp
  src/Gui/Controls/MapView.cpp
  src/Gui/Controls/PdfView.cpp
  src/Gui/Controls/PageRasterizer.cpp
  src/Gui/Controls/TextEditor.cpp
  src/Gui/Controls/ImageView.cpp
  src/Gui/Controls/AudioPlayerControl.cpp
  src/Gui/Controls/VideoPlayerControl.cpp
  src/Media/Image.cpp
  src/Media/ImageCodecs.cpp
  src/Media/Brotli.cpp
  src/Media/BrotliTables.cpp
  src/Media/Zlib.cpp
  src/Media/Zip.cpp
  src/Media/Mp4Writer.cpp
  src/Media/CompoundFile.cpp
  src/Media/CompoundFileWriter.cpp
  src/Media/Cabinet.cpp
  src/Media/CabinetService.cpp
  src/Media/Lzx.cpp
  src/Media/Zstd.cpp
  src/Media/ZstdEncoder.cpp
  src/Media/Xxh3.cpp
  src/Media/Xz.cpp
  src/Media/Lz4.cpp
  src/Media/Lzs.cpp
  src/Media/Lzjh.cpp
  src/Media/Lzo.cpp
  src/Media/Mppc.cpp
  src/Media/Image/Png.cpp
  src/Media/Image/Jpeg.cpp
  src/Media/Image/Bmp.cpp
  src/Media/Image/Gif.cpp
  src/Media/Image/Pnm.cpp
  src/Media/Image/Qoi.cpp
  src/Media/Image/Tga.cpp
  src/Media/Image/Tiff.cpp
  src/Media/Image/Webp.cpp
  src/Media/Image/WebpLossy.cpp
  src/Media/AudioData.cpp
  src/Media/AudioCodecs.cpp
  src/Media/AudioStreaming.cpp
  src/Midi/MidiFile.cpp
  src/Midi/MidiStream.cpp
  src/Midi/SoftwareSynth.cpp
  src/Hardware/Monitor/Edid.cpp
  src/Hardware/Monitor/Monitor.cpp
  src/Hardware/Monitor/MonitorDisplay.cpp
  src/Hardware/Monitor/MonitorRenderers.cpp
  src/Hardware/Monitor/MonitorLayoutStore.cpp
  src/Hardware/Monitor/MonitorRotation.cpp
  src/Hardware/Monitor/MonitorLayout.cpp
  src/Hardware/Monitor/SystemMonitors.cpp
  src/Hardware/MidiDevice/Mpu401.cpp
  src/Hardware/SerialPort/SerialRing.cpp
  src/Hardware/SerialPort/Uart16550.cpp
  src/Hardware/SerialPort/SystemSerialPorts.cpp
  src/Hardware/SerialPort/Usb/UsbCdcAcm.cpp
  src/Hardware/SerialPort/Usb/UsbSerialPorts.cpp
  src/Hardware/ParallelPort/PcParallelPort.cpp
  src/Hardware/ParallelPort/SystemParallelPorts.cpp
  src/Hardware/Firmware/Smbios.cpp
  src/Hardware/Platform/Framework/FrameworkPlatform.cpp
  src/Hardware/Platform/Framework/LedMatrix.cpp
  src/Hardware/Platform/Valve/SteamDeckAcpi.cpp
  src/Hardware/Platform/Valve/ValvePlatform.cpp
  src/Hardware/Platform/Laptop/AcpiWmi.cpp
  src/Hardware/Platform/Laptop/AsusWmi.cpp
  src/Hardware/Platform/Laptop/HpWmi.cpp
  src/Hardware/Platform/Laptop/IntelHid.cpp
  src/Hardware/Platform/Laptop/LaptopChargeLimit.cpp
  src/Hardware/Battery/ChargeLimitControls.cpp
  src/Hardware/Platform/Laptop/LaptopHotkeys.cpp
  src/Hardware/Platform/Laptop/LenovoHotkeys.cpp
  src/Hardware/Platform/Laptop/PlatformHotkeys.cpp
  src/Hardware/MidiDevice/Usb/UsbMidiDescriptors.cpp
  src/Hardware/MidiDevice/Usb/UsbMidiDevice.cpp
  src/Hardware/MidiDevice/Usb/UsbMidiService.cpp
  src/Hardware/GameController/GameControllerCatalog.cpp
  src/Hardware/GameController/GameControllerService.cpp
  src/Hardware/GameController/GamepadServiceCall.cpp
  src/Hardware/GameController/HidGamepad.cpp
  src/Hardware/GameController/SonyProtocol.cpp
  src/Hardware/GameController/SwitchProtocol.cpp
  src/Hardware/GameController/WindowsGamepadService.cpp
  src/Hardware/GameController/XboxProtocol.cpp
  src/Hardware/GameController/Usb/UsbGameController.cpp
  src/Hardware/GameController/Usb/UsbXbox360Wireless.cpp
  src/Hardware/GameController/Usb/XboxWirelessAdapter.cpp
  src/Hardware/GameController/Usb/XboxWirelessFrames.cpp
  src/Hardware/GameController/Valve/SteamProtocol.cpp
  src/Hardware/GameController/Valve/UsbSteamController.cpp
  src/Hardware/SecurityKey/UsbSecurityKey.cpp
  src/SmartCard/Atr.cpp
  src/SmartCard/T1.cpp
  src/SmartCard/Ccid.cpp
  src/SmartCard/SmartCardManager.cpp
  src/SmartCard/SmartCardService.cpp
  src/Hardware/VirtualReality/VrDeviceService.cpp
  src/Hardware/VirtualReality/Valve/LighthouseProtocol.cpp
  src/Hardware/VirtualReality/Valve/UsbLighthouse.cpp
  src/Hardware/GameController/Bluetooth/BluetoothGamepad.cpp
  src/Midi/LiveSynth.cpp
  src/Media/Audio/Pcm.cpp
  src/Media/Audio/Wav.cpp
  src/Media/Audio/Aiff.cpp
  src/Media/Audio/Au.cpp
  src/Media/Audio/Flac.cpp
  src/Media/Audio/Mdct.cpp
  src/Media/Audio/Vorbis.cpp
  src/Media/Audio/Mp3.cpp
  src/Media/Audio/Aac.cpp
  src/Media/Audio/AacEncoder.cpp
  src/Media/Audio/Mp3Encoder.cpp
  src/Media/Audio/VorbisEncoder.cpp
  src/Media/Audio/OpusEncoder.cpp
  src/Media/Audio/Opus.cpp
  src/Media/Audio/OpusCelt.cpp
  src/Media/Audio/OpusFile.cpp
  src/Media/Audio/OpusSilk.cpp
  src/Media/Audio/Alac.cpp
  src/Media/Audio/AlacM4a.cpp
  src/Media/Audio/Caf.cpp
  src/Media/Audio/WavPack.cpp
  src/Media/Audio/Tta.cpp
  src/Media/Audio/Qoa.cpp
  src/Media/Audio/SpeexFile.cpp
  src/Media/Audio/Speex/bits.cpp
  src/Media/Audio/Speex/cb_search.cpp
  src/Media/Audio/Speex/exc_10_16_table.cpp
  src/Media/Audio/Speex/exc_10_32_table.cpp
  src/Media/Audio/Speex/exc_20_32_table.cpp
  src/Media/Audio/Speex/exc_5_256_table.cpp
  src/Media/Audio/Speex/exc_5_64_table.cpp
  src/Media/Audio/Speex/exc_8_128_table.cpp
  src/Media/Audio/Speex/filters.cpp
  src/Media/Audio/Speex/gain_table.cpp
  src/Media/Audio/Speex/gain_table_lbr.cpp
  src/Media/Audio/Speex/hexc_10_32_table.cpp
  src/Media/Audio/Speex/hexc_table.cpp
  src/Media/Audio/Speex/high_lsp_tables.cpp
  src/Media/Audio/Speex/lpc.cpp
  src/Media/Audio/Speex/lsp.cpp
  src/Media/Audio/Speex/lsp_tables_nb.cpp
  src/Media/Audio/Speex/ltp.cpp
  src/Media/Audio/Speex/modes.cpp
  src/Media/Audio/Speex/modes_wb.cpp
  src/Media/Audio/Speex/nb_celp.cpp
  src/Media/Audio/Speex/quant_lsp.cpp
  src/Media/Audio/Speex/sb_celp.cpp
  src/Media/Audio/Speex/speex.cpp
  src/Media/Audio/Speex/speex_arena.cpp
  src/Media/Audio/Speex/speex_callbacks.cpp
  src/Media/Audio/Speex/stereo.cpp
  src/Media/Audio/Speex/vq.cpp
  src/Media/Audio/Speex/window.cpp
  src/Media/Audio/Mp4Audio.cpp
  src/Media/Mp4.cpp
  src/Media/Webm.cpp
  src/Media/WebVtt.cpp
  src/Executable/ElfFile.cpp
  src/Executable/ExecutableKind.cpp
  src/Executable/AppImage.cpp
  src/Executable/PeFile.cpp
  src/Process/Syscall.cpp
  src/Process/Process.cpp
  src/Process/AddressSpace.cpp
  src/Process/PageMap.cpp
  src/Process/ImageCache.cpp
  src/Process/ImageFileCache.cpp
  src/Process/ImageLoader.cpp
  src/Process/UserProgram.cpp
  src/Process/UserPageTables.cpp
  src/Process/WindowsStartup.cpp
  src/Process/WindowsException.cpp
  src/Process/WindowsThreads.cpp
  src/Process/WindowsObjects.cpp
  src/Process/WindowsProcess.cpp
  src/Process/WindowsSystem.cpp
  src/Process/WindowsModules.cpp
  src/Process/WindowsPipes.cpp
  src/Process/WindowsIo.cpp
  src/Process/IoRequest.cpp
  src/Process/WindowsLocks.cpp
  src/Process/WindowsJobs.cpp
  src/Process/WindowsDebug.cpp
  src/Process/AccessCheck.cpp
  src/Process/ObjectPath.cpp
  src/Process/WindowsTokens.cpp
  src/Process/WindowsCrypto.cpp
  src/Process/WindowsDialogs.cpp
  src/Process/WindowsFonts.cpp
  src/Process/WindowsAudio.cpp
  src/Process/WindowsCabinet.cpp
  src/Process/WindowsGamepad.cpp
  src/Process/WindowsVirtGpu.cpp
  src/Process/WindowsMemory.cpp
  src/Process/WindowsSockets.cpp
  src/Process/WindowsUnixSockets.cpp
  src/Process/UnixSockets.cpp
  src/Process/Fifo.cpp
  src/Process/MemoryFile.cpp
  src/Process/DxgBufferFile.cpp
  src/X11/X11DragAndDrop.cpp
  src/X11/X11Drawing.cpp
  src/X11/X11Input.cpp
  src/X11/X11Input2.cpp
  src/X11/X11Requests.cpp
  src/X11/X11SocketServer.cpp
  src/X11/X11Tables.cpp
  src/X11/X11Windows.cpp
  src/Wayland/Dxg/WaylandDxgImage.cpp
  src/Wayland/Media/WaylandClipboardPng.cpp
  src/Wayland/WaylandData.cpp
  src/Wayland/WaylandDragBridge.cpp
  src/Wayland/WaylandDesktop.cpp
  src/Wayland/WaylandDmabuf.cpp
  src/Wayland/WaylandExtras.cpp
  src/Wayland/WaylandInput.cpp
  src/Wayland/WaylandKeymap.cpp
  src/Wayland/WaylandLayerShell.cpp
  src/Wayland/WaylandScale.cpp
  src/Wayland/WaylandServer.cpp
  src/Wayland/WaylandSocketServer.cpp
  src/Wayland/WaylandTablet.cpp
  src/Wayland/WaylandTextInput.cpp
  src/Wayland/WaylandYuv.cpp
  src/Wayland/WaylandSurfaces.cpp
  src/Process/Sockets.cpp
  src/Process/WindowsMailslots.cpp
  src/Process/WindowsEa.cpp
  src/Process/EaList.cpp
  src/Process/ReparseData.cpp
  src/Process/WindowsReparse.cpp
  src/Process/WindowsMisc.cpp
  src/Process/WindowsPorts.cpp
  ${WIN32K_SOURCES}
  src/Process/WindowsRegistry.cpp
  src/Process/RegistryTree.cpp
  src/Process/RegistryStore.cpp
  src/Process/DosWildcard.cpp
  src/Process/Objects.cpp
  src/Process/ModuleLoader.cpp
  src/Process/LinuxSyscalls.cpp
  src/Process/LinuxFiles.cpp
  src/Process/LinuxExec.cpp
  src/Process/LinuxSockets.cpp
  src/Process/LinuxThreads.cpp
  src/Process/LinuxProcess.cpp
  src/Process/LinuxMisc.cpp
  src/Process/LinuxNetworkFiles.cpp
  src/Process/LinuxInetSockets.cpp
  src/Process/LinuxInotify.cpp
  src/Process/LinuxBpf.cpp
  src/Process/LinuxNetlink.cpp
  src/Process/LinuxPacket.cpp
  src/Process/LinuxPacketRing.cpp
  src/Process/LinuxNetlinkMessages.cpp
  src/Process/LinuxAio.cpp
  src/Process/LinuxIpc.cpp
  src/Process/LinuxSignals.cpp
  src/Process/LinuxVdso.cpp
  src/Process/LinuxInput.cpp
  src/Process/LinuxRenderNode.cpp
  src/Process/ProcessFiles.cpp
  src/Process/WindowsFiles.cpp
  src/Process/ProgramEnvironment.cpp
  src/Program/ProgramHost.cpp
  src/Program/ProgramRunner.cpp
  src/Program/AppImageLaunch.cpp
  src/Program/AppRunScript.cpp
  src/Program/LinuxShell.cpp
  src/Program/ShellTools.cpp
  src/Program/EmulatedTask.cpp
  src/Emulation/GuestCpu.cpp
  src/Emulation/EmulatedProcess.cpp
  src/Emulation/X86_64Cpu.cpp
  src/EmulationJit/AArch64Jit.cpp
  src/EmulationJit/GuestJit.cpp
  src/EmulationJit/RiscV64Jit.cpp
  src/EmulationJit/X86_64Jit.cpp
  src/EmulationJit/X86_64JitDecode.cpp
  src/Emulation/SoftFloat.cpp
  src/Emulation/SoftFloatExt.cpp
  src/Emulation/SoftFloatExtMath.cpp
  src/Emulation/X86_64X87.cpp
  src/Emulation/X86_64Vex.cpp
  src/Emulation/X86_64Crypto.cpp
  src/Emulation/X86_64Misc.cpp
  src/Emulation/X86_64Mmx.cpp
  src/Emulation/X86_64Amx.cpp
  src/Emulation/X86_64Xop.cpp
  src/Emulation/X86_64Lwp.cpp
  src/Emulation/X86_64Cet.cpp
  src/Emulation/X86_64Segment.cpp
  src/Emulation/X86_64Apx.cpp
  src/Emulation/X86_64EvexBf16.cpp
  src/Emulation/X86_64Evex.cpp
  src/Emulation/X86_64EvexMisc.cpp
  src/Emulation/X86_64EvexFp.cpp
  src/Emulation/X86_64EvexFp16.cpp
  src/Emulation/X86_64EvexExt.cpp
  src/Emulation/AArch64Cpu.cpp
  src/Emulation/AArch64Fp.cpp
  src/Emulation/AArch64Simd.cpp
  src/Emulation/AArch64Crypto.cpp
  src/Emulation/AArch64Sve.cpp
  src/Emulation/AArch64SveInt.cpp
  src/Emulation/AArch64SveMem.cpp
  src/Emulation/AArch64SvePred.cpp
  src/Emulation/AArch64SvePermute.cpp
  src/Emulation/AArch64SveFloat.cpp
  src/Emulation/AArch64Sve2.cpp
  src/Emulation/AArch64Sme.cpp
  src/Emulation/AArch64Sme2.cpp
  src/Emulation/AArch64Fp8.cpp
  src/Emulation/AArch64Fp8Neon.cpp
  src/Emulation/AArch64Fp8Sve.cpp
  src/Emulation/AArch64Lut.cpp
  src/Emulation/AArch64NeonShift.cpp
  src/Emulation/AArch64NeonThree.cpp
  src/Emulation/AArch64NeonElement.cpp
  src/Emulation/AArch64NeonTwo.cpp
  src/Emulation/AArch64NeonDiff.cpp
  src/Emulation/LoongArch64Cpu.cpp
  src/Emulation/LoongArch64Fp.cpp
  src/Emulation/RiscV64Cpu.cpp
  src/Emulation/RiscV64Fp.cpp
  src/Emulation/RiscV64Crypto.cpp
  src/Emulation/RiscV64Privileged.cpp
  src/Emulation/RiscV64Machine.cpp
  src/Emulation/RiscV64Vector.cpp
  src/Emulation/RiscV64VectorInt.cpp
  src/Emulation/RiscV64VectorBits.cpp
  src/Emulation/RiscV64VectorCrypto.cpp
  src/Emulation/RiscV64VectorFp.cpp
  src/Process/WindowsSyscalls.cpp
  src/Media/Dash.cpp
  src/Media/DashClient.cpp
  src/Media/Audio/WebmAudio.cpp
  src/Media/MseParsers.cpp
  src/Media/MseBuffer.cpp
  src/Media/MseHub.cpp
  src/Media/Eme.cpp
  src/Media/VideoFiles.cpp
  src/Media/VideoContainer.cpp
  src/Media/MediaCodecs.cpp
  src/Video/AviFile.cpp
  src/Video/AviWriter.cpp
  src/Video/OggFile.cpp
  src/Video/MpegStreamFile.cpp
  src/Video/FlvFile.cpp
  src/Video/IvfFile.cpp
  src/Video/VideoPlayer.cpp
  src/Hardware/VideoCodec/VideoTypes.cpp
  src/Hardware/VideoCodec/VideoFrameBuffer.cpp
  src/Hardware/VideoCodec/ColorConvert.cpp
  src/Hardware/VideoCodec/VideoProcess.cpp
  src/Hardware/VideoCodec/Dxva/DxvaDecoder.cpp
  src/Hardware/VideoCodec/Dxva/DxvaH264.cpp
  src/Hardware/VideoCodec/Dxva/DxvaMpeg2.cpp
  src/Hardware/VideoCodec/Dxva/DxvaVp9.cpp
  src/Hardware/VideoCodec/Dxva/DxvaHevc.cpp
  src/Hardware/VideoCodec/Dxva/DxvaAv1.cpp
  src/Hardware/VideoCodec/Dxva/DxvaVc1.cpp
  src/Hardware/VideoCodec/Dxva/DxvaMpeg4.cpp
  src/Hardware/VideoCodec/SystemVideoCodecs.cpp
  src/Hardware/VideoCodec/AMD/AmdIpDiscovery.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnFirmware.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnGenerations.cpp
  src/Hardware/VideoCodec/AMD/AmdVcn1.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6.cpp
  src/Hardware/VideoCodec/AMD/AmdVce3.cpp
  src/Hardware/VideoCodec/AMD/AmdVce3Ring.cpp
  src/Hardware/VideoCodec/AMD/AmdVce3Messages.cpp
  src/Hardware/VideoCodec/AMD/AmdVce3Encoder.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6Ring.cpp
  src/Hardware/VideoCodec/AMD/AmdSmu7.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGfx8Firmware.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdSmu7Ucode.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGfx8.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGfx8Compute.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGmc8.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdIh3.cpp
  src/Hardware/Bus/Pci/PciMsi.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdVbios.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdGpuProbe.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdSoc21Probe.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdCarveOut.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdPsp13.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Firmware.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Device.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdVmHub.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Rings.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Mes.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11UserQueueTest.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11DrawTest.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Draw.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11RenderDraw.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdImageHeap.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Isa.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGpuVm.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AtomBios.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AtomConnectors.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AtomI2c.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdDdc.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/I2cEdid.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdAux.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdPanelPower.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Dpcd.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/DpLinkTrain.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdDpSource.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdModeSet.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdMonitor.cpp
  src/Hardware/Acpi/AcpiResources.cpp
  src/Hardware/Bus/I2c/DesignWareI2c.cpp
  src/Hardware/Bus/I2c/HidInputMap.cpp
  src/Hardware/Bus/Ish/IshIpc.cpp
  src/Hardware/Bus/Ish/Ishtp.cpp
  src/Hardware/Bus/Ish/IshHid.cpp
  src/Hardware/Bus/Ish/IshDriver.cpp
  src/Hardware/Bus/I2c/I2cHidDevice.cpp
  src/Hardware/Bus/I2c/IntelGpio.cpp
  src/Hardware/Bus/I2c/LpssI2c.cpp
  src/Hardware/Mouse/I2c/I2cHidPointer.cpp
  src/Hardware/Pen/CompositePen.cpp
  src/Hardware/Pen/PenMouse.cpp
  src/Hardware/Pen/I2c/I2cHidPen.cpp
  src/Hardware/Touch/CompositeTouch.cpp
  src/Hardware/Touch/LinuxMultitouch.cpp
  src/Hardware/Touch/TouchTracker.cpp
  src/Hardware/Touch/Virtio/VirtioTouch.cpp
  src/Hardware/Sensor/SensorHub.cpp
  src/Hardware/Sensor/HidSensor.cpp
  src/Hardware/Sensor/AcpiAmbientLight.cpp
  src/Hardware/Sensor/AmdSfh/AmdSfhDriver.cpp
  src/Hardware/Mouse/I2c/PlatformI2cHid.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltDevices.cpp
  src/Hardware/Bus/Pci/PciMsix.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltCio.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltKeys.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltNet.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltPower.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltNvm.cpp
  src/Hardware/Bus/Thunderbolt/Usb4Domain.cpp
  src/Hardware/Bus/Thunderbolt/Usb4Policy.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltXdomainHost.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltRing.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltXdomain.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltControl.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltIcl.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltIcm.cpp
  src/Hardware/Bus/Thunderbolt/ThunderboltDriver.cpp
  src/Hardware/Bluetooth/BtCrypto.cpp
  src/Hardware/Bluetooth/BondFile.cpp
  src/Hardware/Bluetooth/L2cap.cpp
  src/Hardware/Bluetooth/Att.cpp
  src/Hardware/Bluetooth/Gatt.cpp
  src/Hardware/Bluetooth/Smp.cpp
  src/Hardware/Bluetooth/HciBluetoothAdapter.cpp
  src/Hardware/Bluetooth/HidOverGatt.cpp
  src/Hardware/Bluetooth/Sdp.cpp
  src/Hardware/Bluetooth/HidpHost.cpp
  src/Hardware/Bluetooth/HciPackets.cpp
  src/Hardware/Bluetooth/UsbHciTransport.cpp
  src/Hardware/Bluetooth/HciController.cpp
  src/Hardware/Bluetooth/IntelBluetooth.cpp
  src/Hardware/Bluetooth/BluetoothService.cpp
  src/Hardware/WirelessInterface/WifiAdapterCatalog.cpp
  src/Hardware/WirelessInterface/WifiAdapterProbe.cpp
  src/Hardware/WirelessInterface/WifiChipFactory.cpp
  src/Hardware/WirelessInterface/WifiFirmwareSource.cpp
  src/Hardware/WirelessInterface/Intel/IntelWifiModels.cpp
  src/Hardware/WirelessInterface/Intel/IntelWifiChip.cpp
  src/Hardware/WirelessInterface/Realtek/RealtekUsbRegisters.cpp
  src/Hardware/WirelessInterface/Realtek/RealtekWifi.cpp
  src/Hardware/WirelessInterface/Realtek/RealtekWifiModels.cpp
  src/Hardware/WirelessInterface/Realtek/RtwEfuse.cpp
  src/Hardware/WirelessInterface/Realtek/RtwFirmware.cpp
  src/Hardware/WirelessInterface/Realtek/RtwPowerSequence.cpp
  src/Hardware/WirelessInterface/MediaTek/MediaTekWifi.cpp
  src/Hardware/WirelessInterface/MediaTek/MediaTekWifiModels.cpp
  src/Hardware/WirelessInterface/MediaTek/Mt7921Chip.cpp
  src/Hardware/WirelessInterface/MediaTek/Mt7921Pcie.cpp
  src/Hardware/WirelessInterface/MediaTek/MtFirmware.cpp
  src/Hardware/WirelessInterface/MediaTek/MtMcu.cpp
  src/Hardware/WirelessInterface/MediaTek/MtUsb.cpp
  src/Hardware/WirelessInterface/Qualcomm/Ath10kBmi.cpp
  src/Hardware/WirelessInterface/Qualcomm/Ath10kChip.cpp
  src/Hardware/WirelessInterface/Qualcomm/Ath10kHw.cpp
  src/Hardware/WirelessInterface/Qualcomm/Ath10kPci.cpp
  src/Hardware/WirelessInterface/Qualcomm/Ath11kChip.cpp
  src/Hardware/WirelessInterface/Qualcomm/AthFirmware.cpp
  src/Hardware/WirelessInterface/Qualcomm/AthMhi.cpp
  src/Hardware/WirelessInterface/Qualcomm/QualcommWifi.cpp
  src/Hardware/WirelessInterface/Qualcomm/QualcommWifiModels.cpp
  src/Hardware/WirelessInterface/Broadcom/BrcmfBackplane.cpp
  src/Hardware/WirelessInterface/Broadcom/BrcmfChip.cpp
  src/Hardware/WirelessInterface/Broadcom/BrcmfFirmware.cpp
  src/Hardware/WirelessInterface/Broadcom/BrcmfPcie.cpp
  src/Hardware/WirelessInterface/Broadcom/BrcmfSdio.cpp
  src/Hardware/WirelessInterface/Broadcom/BroadcomWifiModels.cpp
  src/Hardware/WirelessInterface/Intel/IwlDevices.cpp
  src/Hardware/WirelessInterface/Intel/IwlErrorLog.cpp
  src/Hardware/WirelessInterface/RateScaler.cpp
  src/Hardware/WirelessInterface/Intel/IwlFirmware.cpp
  src/Hardware/WirelessInterface/Intel/IwlPcie.cpp
  src/Hardware/WirelessInterface/Intel/IwlFwLoad.cpp
  src/Hardware/WirelessInterface/Intel/IwlRx.cpp
  src/Hardware/WirelessInterface/Intel/IwlTx.cpp
  src/Hardware/WirelessInterface/Intel/IwlTransport.cpp
  src/Hardware/WirelessInterface/Intel/IwlNvm.cpp
  src/Hardware/WirelessInterface/Intel/IwlInit.cpp
  src/Hardware/WirelessInterface/Intel/IwlDriver.cpp
  src/Hardware/WirelessInterface/Intel/IwlMvm.cpp
  src/Hardware/WirelessInterface/Intel/IwlScan.cpp
  src/Hardware/WirelessInterface/Intel/IwlLink.cpp
  src/Hardware/WirelessInterface/Intel/IwlWireless.cpp
  src/Hardware/WirelessInterface/Ieee80211Scan.cpp
  src/Hardware/WirelessInterface/Ieee80211Ht.cpp
  src/Hardware/WirelessInterface/Ieee80211Frames.cpp
  src/Hardware/WirelessInterface/Ieee80211Association.cpp
  src/Hardware/WirelessInterface/Wpa2.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnIsa.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnEmu.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnCompiler.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnDraw.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnTexture.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnTiling.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnPm4.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnState.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnCp.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdVegaDraw.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdAsicReset.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdIrq.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdSdma3.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdDce11.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/EdidAudio.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.cpp
  src/Hardware/GraphicsProcessingUnit/AMD/AmdVegaM.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6Messages.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6AvcDecoder.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6HevcDecoder.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6Mpeg2Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6Mpeg4Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdUvd6Vc1Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdGmc8Memory.cpp
  src/Hardware/VideoCodec/AMD/AmdRavenMemory.cpp
  src/Hardware/VideoCodec/AMD/AmdVcn1Ring.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnAvcDecoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnHevcDecoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnVp9Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnAv1Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnMpeg2Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnVc1Decoder.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnSelfTest.cpp
  src/Hardware/VideoCodec/AMD/AmdVcnDecodeMessages.cpp
  src/Hardware/VideoCodec/AMD/AmdMediaEngineHw.cpp
  src/Hardware/VideoCodec/NVIDIA/NvidiaMediaEngineHw.cpp
  src/Hardware/VideoCodec/Intel/IntelMediaEngineHw.cpp
  src/Hardware/VideoCodec/Intel/IntelMfxCommands.cpp
  src/Hardware/VideoCodec/Intel/IntelAvcDecode.cpp
  src/Hardware/VideoCodec/Intel/IntelTiling.cpp
  src/Hardware/VideoCodec/Intel/IntelAvcSession.cpp
  src/Hardware/VideoCodec/Intel/IntelAvcHeaders.cpp
  src/Hardware/VideoCodec/Intel/IntelEncodeCommands.cpp
  src/Hardware/VideoCodec/Intel/IntelAvcVdencEncoder.cpp
  src/Hardware/VideoCodec/Intel/IntelHevcHeaders.cpp
  src/Hardware/VideoCodec/Intel/IntelHevcEncodeCommands.cpp
  src/Hardware/VideoCodec/Intel/IntelHevcVdencEncoder.cpp
  src/Hardware/VideoCodec/Intel/IntelEngineBuffers.cpp
  src/Hardware/VideoCodec/Intel/IntelMpeg2Session.cpp
  src/Hardware/VideoCodec/Intel/IntelVc1Session.cpp
  src/Hardware/VideoCodec/Intel/IntelHevcSession.cpp
  src/Hardware/VideoCodec/Intel/IntelVp9Probs.cpp
  src/Hardware/VideoCodec/Intel/IntelVp9Session.cpp
  src/Hardware/VideoCodec/Intel/IntelAvpCommands.cpp
  src/Hardware/VideoCodec/Intel/IntelAv1Cdf.cpp
  src/Hardware/VideoCodec/Intel/IntelAv1Session.cpp
  src/Hardware/VideoCodec/Intel/IntelMediaVideoEngine.cpp
  src/Hardware/VideoCodec/Software/SoftwareVideoCodec.cpp
  src/Hardware/VideoCodec/Software/Theora.cpp
  src/Hardware/Printer/PrinterTypes.cpp
  src/Hardware/Printer/Halftone.cpp
  src/Hardware/Printer/PrintJob.cpp
  src/Hardware/Printer/TextLayout.cpp
  src/Hardware/Printer/PrintTransport.cpp
  src/Hardware/Printer/NetworkPrinter.cpp
  src/Hardware/Printer/SystemPrinters.cpp
  src/Hardware/Printer/Brother/BrotherHl2070n.cpp
  src/Hardware/Printer/PrinterMonitor.cpp
  src/Hardware/Printer/PrinterAlertListener.cpp
  src/Hardware/Printer/IppPrinter.cpp
  src/Hardware/Printer/PrinterDiscovery.cpp
  src/Hardware/Printer/PrinterFactory.cpp
  src/Hardware/Printer/Usb/Ieee1284.cpp
  src/Hardware/Printer/Usb/Dot4.cpp
  src/Hardware/Printer/Usb/UsbPrinter.cpp
  src/Hardware/VideoCodec/Software/JpegDecoder.cpp
  src/Hardware/VideoCodec/Software/H264Syntax.cpp
  src/Hardware/VideoCodec/Software/H264Parser.cpp
  src/Hardware/VideoCodec/Software/H264Dpb.cpp
  src/Hardware/VideoCodec/Software/H264Encoder.cpp
  src/Hardware/VideoCodec/Software/H264PictureEncoder.cpp
  src/Hardware/VideoCodec/Software/H264PictureEncoderSyntax.cpp
  src/Hardware/VideoCodec/Software/MotionEstimator.cpp
  src/Hardware/VideoCodec/Software/VideoRateControl.cpp
  src/Hardware/VideoCodec/Software/H264Macroblock.cpp
  src/Hardware/VideoCodec/Software/H264Cabac.cpp
  src/Hardware/VideoCodec/Software/H264Predict.cpp
  src/Hardware/VideoCodec/Software/H264Deblock.cpp
  src/Hardware/VideoCodec/Software/H265.cpp
  src/Hardware/VideoCodec/Software/H265Syntax.cpp
  src/Hardware/VideoCodec/Software/H265Picture.cpp
  src/Hardware/VideoCodec/Software/H265Slice.cpp
  src/Hardware/VideoCodec/Software/H265Predict.cpp
  src/Hardware/VideoCodec/Software/H265Filter.cpp
  src/Hardware/VideoCodec/Software/H265PictureEncoder.cpp
  src/Hardware/VideoCodec/Software/Mpeg2Syntax.cpp
  src/Hardware/VideoCodec/Software/Mpeg2Slice.cpp
  src/Hardware/VideoCodec/Software/Mpeg2Recon.cpp
  src/Hardware/VideoCodec/Software/Mpeg4Headers.cpp
  src/Hardware/VideoCodec/Software/Mpeg4Syntax.cpp
  src/Hardware/VideoCodec/Software/Mpeg4Recon.cpp
  src/Hardware/VideoCodec/Software/Vc1Syntax.cpp
  src/Hardware/VideoCodec/Software/Vc1Block.cpp
  src/Hardware/VideoCodec/Software/Vc1Recon.cpp
  src/Hardware/VideoCodec/Software/Vp8.cpp
  src/Hardware/VideoCodec/Software/Vp9.cpp
  src/Hardware/VideoCodec/Software/Vp9Syntax.cpp
  src/Hardware/VideoCodec/Software/Vp9Recon.cpp
  src/Hardware/VideoCodec/Software/Vp9LoopFilter.cpp
  src/Hardware/VideoCodec/Software/Av1.cpp
  src/Hardware/VideoCodec/Software/Av1Frame.cpp
  src/Hardware/VideoCodec/Software/Av1Decode.cpp
  src/Hardware/VideoCodec/Software/Av1Recon.cpp
  src/Hardware/VideoCodec/Software/Av1Obu.cpp
  src/Hardware/VideoCodec/Software/Av1Cdf.cpp
  src/Hardware/VideoCodec/Software/Av1Itx.cpp
  src/Hardware/VideoCodec/Software/Av1Ipred.cpp
  src/Hardware/VideoCodec/Software/Av1Mc.cpp
  src/Hardware/VideoCodec/Software/Av1Wedge.cpp
  src/Hardware/VideoCodec/Software/Av1Warp.cpp
  src/Hardware/VideoCodec/Software/Av1Refmvs.cpp
  src/Hardware/VideoCodec/Software/Av1LoopFilter.cpp
  src/Hardware/VideoCodec/Software/Av1Cdef.cpp
  src/Hardware/VideoCodec/Software/Av1LoopRestoration.cpp
  src/Hardware/VideoCodec/Software/Av1SuperRes.cpp
  src/Hardware/VideoCodec/Software/Av1FilmGrain.cpp
  src/Hardware/VideoCodec/Software/Av1PictureEncoder.cpp
  src/Hardware/VideoCodec/Software/Av1EncBitstream.cpp
  src/Hardware/VideoCodec/Software/JpegEncoder.cpp
  src/Gui/Controls/Menu.cpp
  src/Gui/Windows/Frame.cpp
  src/Gui/Windows/TabFrame.cpp
  src/Gui/Windows/WindowManager.cpp
  src/Gui/Windows/WindowSwitcher.cpp
  src/Gui/MessageDialog.cpp
  src/Gui/NoticeDialog.cpp
  src/Graphics/Graphics3D/Software/SoftwareDevice.cpp
  src/Hardware/x86_64/port.S
)

target_include_directories(BOOTX64 PRIVATE src)
# The VPN client (src/Network/Vpn and one folder per protocol).
file(GLOB_RECURSE TCOS_VPN_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/Network/Vpn/*.cpp)
target_sources(BOOTX64 PRIVATE ${TCOS_VPN_SOURCES})
# The root certificates built into the image (.incbin looks for the file from the source folder).
set_source_files_properties(src/Network/Tls/CaBundle.S PROPERTIES COMPILE_OPTIONS "-I${CMAKE_SOURCE_DIR}" OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/certs/ca-bundle.pem)
# The logo built into the image (assets/logo.png).
set_source_files_properties(src/Graphics/Logo/Logo.S PROPERTIES COMPILE_OPTIONS "-I${CMAKE_SOURCE_DIR}" OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/assets/logo.png)
set_target_properties(BOOTX64 PROPERTIES SUFFIX ".efi")

target_compile_options(BOOTX64 PRIVATE
  -ffreestanding -fno-stack-protector -mno-red-zone -fshort-wchar
  -Wall -Wextra -g ${TCOS_KERNEL_OPT_FLAG}
  $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-threadsafe-statics>
)
# (the C sources: vulkan-1.dll's SPIR-V translator, which the 3D test's Vulkan path carries, and the Vulkan driver's Venus backend, the kernel's own Vulkan on
# the host's driver (src/Graphics/Graphics3D/Venus/KernelVulkan.h); both are the driver's code as it is)
set_source_files_properties(src/Desktop/CubeSpirvTranslator.c PROPERTIES COMPILE_OPTIONS "-std=gnu11;-Wno-unused-parameter;-Wno-unused-function;-Wno-sign-compare")
set_source_files_properties(src/Graphics/Graphics3D/Venus/KernelVulkan.c PROPERTIES COMPILE_OPTIONS
  "-std=gnu11;-Wno-unused-parameter;-Wno-unused-function;-Wno-sign-compare;-Wno-missing-field-initializers;-I${CMAKE_SOURCE_DIR}/src/Vulkan")
# Keep frame pointers so gdb backtraces work.
target_compile_options(BOOTX64 PRIVATE -fno-omit-frame-pointer)

# The software media codecs are inner loops over samples and pixels, written with bounds-checked views: at -O1 (a Debug kernel) none of those accessors
# is inlined and a video decodes several times slower than it plays. They are always built at -O2 or more (a source file's options come after the
# target's, so this decides). -DTCOS_CODEC_OPT=-O1 puts them back for stepping through one in a debugger.
set(TCOS_CODEC_OPT "" CACHE STRING "Optimization flag of the software media codecs; empty: -O2, or the kernel's level if that is higher")
if(TCOS_CODEC_OPT)
  set(TCOS_CODEC_OPT_FLAG ${TCOS_CODEC_OPT})
elseif(TCOS_KERNEL_OPT_FLAG MATCHES "^-O[3-9]$|^-Ofast$")
  set(TCOS_CODEC_OPT_FLAG ${TCOS_KERNEL_OPT_FLAG})
else()
  set(TCOS_CODEC_OPT_FLAG -O2)
endif()
file(GLOB TCOS_CODEC_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/src/Hardware/VideoCodec/Software/*.cpp ${CMAKE_SOURCE_DIR}/src/Hardware/VideoCodec/ColorConvert.cpp
  ${CMAKE_SOURCE_DIR}/src/Hardware/VideoCodec/VideoProcess.cpp ${CMAKE_SOURCE_DIR}/src/Hardware/VideoCodec/Dxva/*.cpp
  ${CMAKE_SOURCE_DIR}/src/Media/Audio/*.cpp ${CMAKE_SOURCE_DIR}/src/Media/Audio/Speex/*.cpp ${CMAKE_SOURCE_DIR}/src/Media/AudioCodecs.cpp ${CMAKE_SOURCE_DIR}/src/Media/Image/*.cpp
  ${CMAKE_SOURCE_DIR}/src/Media/ImageCodecs.cpp ${CMAKE_SOURCE_DIR}/src/Audio/Resampler.cpp)
set_source_files_properties(${TCOS_CODEC_SOURCES} PROPERTIES COMPILE_OPTIONS "${TCOS_CODEC_OPT_FLAG}")
message(STATUS "Media codec optimization: ${TCOS_CODEC_OPT_FLAG}")

# The assistant's arithmetic (docs/Assistant.md). Matrix products are nearly all the work a model is; the AVX2 version is called only on processors that
# have it, by threads whose wide registers the kernel keeps. (Windows' calling convention does not keep the stack aligned to 32 bytes, and GCC would use
# aligned moves there all the same: the assembler makes unaligned ones of them, which cost the same.)
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/Ai/VectorMath.cpp ${CMAKE_SOURCE_DIR}/src/Ai/TensorType.cpp ${CMAKE_SOURCE_DIR}/src/Ai/IqBlocks.cpp ${CMAKE_SOURCE_DIR}/src/Ai/CpuTensorDevice.cpp
  ${CMAKE_SOURCE_DIR}/src/Ai/NpuTensorDevice.cpp PROPERTIES COMPILE_OPTIONS "-O3")
if(TCOS_ARCH STREQUAL "x86_64")
  set_source_files_properties(${CMAKE_SOURCE_DIR}/src/Ai/VectorMathAvx2.cpp PROPERTIES COMPILE_OPTIONS "-O3;-mavx2;-mfma;-mf16c;-Wa,-muse-unaligned-vector-move")
endif()

option(TCOS_USERMODE_DEMO "Run two small programs in ring 3 at boot (x86-64)" OFF)
option(TCOS_USERMODE_DEMO_PAIR "With TCOS_USERMODE_DEMO_PROGRAM: also run it twice at the same time, as \"server\" and \"client\"" OFF)
if(TCOS_USERMODE_DEMO)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_USERMODE_DEMO)
endif()
if(TCOS_USERMODE_DEMO_PAIR)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_USERMODE_DEMO_PAIR)
endif()

# A PE program to run once, after all hardware is ready (not before, like TCOS_USERMODE_DEMO): works around a firmware-driver-detach bug a PE program's
# execution triggers (see the "usermode-windows" project memory), by running after every detach_firmware_drivers() caller (network, storage) instead of
# before it. Independent of TCOS_USERMODE_DEMO, so it can run without the full built-in demo.
set(TCOS_WINE_TEST_PROGRAM "" CACHE FILEPATH "A PE program to run once, after all hardware bring-up (a TCOS_USERMODE_DEMO alternative that avoids the firmware-driver-detach bug)")
if(TCOS_WINE_TEST_PROGRAM)
  file(WRITE ${CMAKE_BINARY_DIR}/wine_test_program.S
    ".section .rdata,\"dr\"\n.balign 16\n.global tcos_wine_test_program\ntcos_wine_test_program:\n.incbin \"${TCOS_WINE_TEST_PROGRAM}\"\n.global tcos_wine_test_program_end\ntcos_wine_test_program_end:\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TCOS_WINE_TEST_PROGRAM})
  target_sources(BOOTX64 PRIVATE ${CMAKE_BINARY_DIR}/wine_test_program.S)
  set_source_files_properties(${CMAKE_BINARY_DIR}/wine_test_program.S PROPERTIES OBJECT_DEPENDS ${TCOS_WINE_TEST_PROGRAM})
  target_compile_definitions(BOOTX64 PRIVATE TCOS_WINE_TEST_PROGRAM)
  # More files for C:\\Windows\\System32 (DLLs the test program uses, say): a ;-separated list.
  set(TCOS_WINE_TEST_FILES "" CACHE STRING "Files TCOS_WINE_TEST_PROGRAM puts next to it in C:\\Windows\\System32")
  set(_wine_test_files_s ".section .rdata,\"dr\"\n.balign 16\n")
  set(_wine_test_table "")
  set(_wine_test_index 0)
  foreach(_file ${TCOS_WINE_TEST_FILES})
    get_filename_component(_name ${_file} NAME)
    string(APPEND _wine_test_files_s ".balign 16\ntcos_wine_test_file_${_wine_test_index}:\n.incbin \"${_file}\"\ntcos_wine_test_file_${_wine_test_index}_end:\ntcos_wine_test_name_${_wine_test_index}:\n.asciz \"${_name}\"\n")
    string(APPEND _wine_test_table ".quad tcos_wine_test_name_${_wine_test_index}, tcos_wine_test_file_${_wine_test_index}, tcos_wine_test_file_${_wine_test_index}_end\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_file})
    math(EXPR _wine_test_index "${_wine_test_index}+1")
  endforeach()
  string(APPEND _wine_test_files_s ".balign 8\n.global tcos_wine_test_files\ntcos_wine_test_files:\n${_wine_test_table}.global tcos_wine_test_file_count\ntcos_wine_test_file_count:\n.quad ${_wine_test_index}\n")
  file(WRITE ${CMAKE_BINARY_DIR}/wine_test_files.S "${_wine_test_files_s}")
  target_sources(BOOTX64 PRIVATE ${CMAKE_BINARY_DIR}/wine_test_files.S)
  set_source_files_properties(${CMAKE_BINARY_DIR}/wine_test_files.S PROPERTIES OBJECT_DEPENDS "${TCOS_WINE_TEST_FILES}")
endif()
# ntdll.dll, kernel32.dll, ucrtbase.dll and msvcrt.dll for Windows programs (src/Windows): freestanding DLLs built with the same mingw compiler. They are not part of the kernel: they are
# files of the primary disk image (/Windows/Windows/System32, see `primary` below) that the loader maps into each Windows process. kernel32.dll is linked against ntdll's import
# library, as a real one would be.
if(TCOS_ARCH STREQUAL "x86_64")
  set(WINDOWS_DIR ${CMAKE_BINARY_DIR}/windows)
  # (-fno-strict-aliasing: the Windows interfaces pass one structure as another all the time, an OSVERSIONINFOEXW as an OSVERSIONINFOW say, which is what their compiler
  # allows; with strict aliasing GCC took a read of such a field for an uninitialised one and compiled RtlVerifyVersionInfo down to a constant failure.)
  set(WINDOWS_DLL_FLAGS -O2 -Wall -Wextra -Wno-unused-parameter -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -fno-stack-protector -fno-strict-aliasing
      -fasynchronous-unwind-tables -nostdlib -shared -Wl,--entry=DllMain)
  file(GLOB WINDOWS_HEADERS ${CMAKE_SOURCE_DIR}/src/Windows/*.h)
  set(WINDOWS_STUBS_C ${CMAKE_SOURCE_DIR}/src/Windows/stubs/stubs.c)
  # The exports that are not implemented yet (src/Windows/stubs/<dll>.inc, see scripts/gen-windows-stubs.py) are compiled in as functions that do nothing: ntdll.dll's
  # answer STATUS_NOT_IMPLEMENTED, a graphics library's answer the failure value of its functions (E_NOTIMPL, a GpStatus error, FALSE), and a line X(Name, result[, error])
  # in a list gives its own failure value and last error.
  function(windows_stub_flags out dll result)
    if(EXISTS ${CMAKE_SOURCE_DIR}/src/Windows/stubs/${dll}.inc)
      set(${out} -Wno-builtin-declaration-mismatch -DSTUB_FILE=${dll}.inc -DSTUB_RESULT=${result} ${WINDOWS_STUBS_C} PARENT_SCOPE)
    else()
      set(${out} -Wno-builtin-declaration-mismatch -DSTUB_RESULT=${result} ${WINDOWS_STUBS_C} PARENT_SCOPE)
    endif()
  endfunction()
  windows_stub_flags(ntdll_stubs ntdll 0xC0000002u)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/ntdll.dll ${WINDOWS_DIR}/libntdll.a
    COMMAND ${CMAKE_COMMAND} -E make_directory ${WINDOWS_DIR}
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${ntdll_stubs} -Wl,--image-base=0x180000000 -Wl,--out-implib=${WINDOWS_DIR}/libntdll.a
            -o ${WINDOWS_DIR}/ntdll.dll ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/ntdll.c ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/security.c ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/token.c
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/ntdll.c ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/security.c ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/security.h ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/token.c ${CMAKE_SOURCE_DIR}/src/Windows/ntsec.h ${CMAKE_SOURCE_DIR}/src/Windows/tcos_token.h ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/except.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/xstate.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/vectored.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/heap.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/format.inc ${CMAKE_SOURCE_DIR}/src/Windows/libc_string.inc ${CMAKE_SOURCE_DIR}/src/Windows/fmtengine.inc ${WINDOWS_HEADERS} ${CMAKE_SOURCE_DIR}/src/Windows/stubs/ntdll.inc ${WINDOWS_STUBS_C} ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/services.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/zw.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtl.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/libc.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtl2.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtl3.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/atom.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/ps.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/sec.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/status.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/casetab.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/normalize.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/uilang.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/locale_names.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/unidata.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/idn_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/reg.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/sync.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/threadpool.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/etw.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtlx1.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtlx2.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/rtlx3.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/ntwrap.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/ldr2.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/fls.inc ${CMAKE_SOURCE_DIR}/src/Windows/ntdll/actctx.inc
    COMMENT "Building ntdll.dll")
  windows_stub_flags(kernel32_stubs kernel32 0)
  # (kernel32.rc: its version resource, which programs read the version of Windows from)
  string(REGEX REPLACE "gcc$" "windres" WINDOWS_WINDRES ${CMAKE_C_COMPILER})
  add_custom_command(OUTPUT ${WINDOWS_DIR}/kernel32.dll
    COMMAND ${WINDOWS_WINDRES} -O coff -o ${WINDOWS_DIR}/kernel32_rc.o ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.rc
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${kernel32_stubs} -Wl,--image-base=0x180200000 -o ${WINDOWS_DIR}/kernel32.dll
            ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.c ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.def ${WINDOWS_DIR}/kernel32_rc.o ${WINDOWS_DIR}/libntdll.a
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.rc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.c ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/extra.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/extra2.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/volume.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/extra3.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/console.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/legacy.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/fmtmsg.inc ${CMAKE_SOURCE_DIR}/src/Windows/fmtengine.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/time.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/comm.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/profile.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/appmodel.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/memory.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/nls.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/actctx.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/codepage.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/codepage_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/ctype_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/idn_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/idn.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/locale.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/nls2.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/geo_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/locale_data.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/rsrcupdate.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/extra4.inc ${CMAKE_SOURCE_DIR}/src/Windows/kernel32/kernel32.def ${WINDOWS_DIR}/libntdll.a ${WINDOWS_HEADERS} ${CMAKE_SOURCE_DIR}/src/Windows/stubs/kernel32.inc ${WINDOWS_STUBS_C}
    COMMENT "Building kernel32.dll")
  # kernelbase.dll (src/Windows/kernelbase): a part of the base API (the console control handlers), and for the rest forwarders to kernel32.dll, made from the exports
  # of the kernel32.dll just built (scripts/gen-kernelbase-def.py). kernel32.dll forwards the functions kernelbase implements to it, as on Windows.
  add_custom_command(OUTPUT ${WINDOWS_DIR}/kernelbase.dll
    COMMAND python3 ${CMAKE_SOURCE_DIR}/scripts/gen-kernelbase-def.py ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_DIR}/kernelbase.def
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} -Wl,--image-base=0x180500000 -o ${WINDOWS_DIR}/kernelbase.dll
            ${CMAKE_SOURCE_DIR}/src/Windows/kernelbase/kernelbase.c ${WINDOWS_DIR}/kernelbase.def ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/kernelbase/kernelbase.c ${CMAKE_SOURCE_DIR}/scripts/gen-kernelbase-def.py ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_HEADERS}
    COMMENT "Building kernelbase.dll")
  # ucrtbase.dll (src/Windows/ucrtbase): the Universal CRT, which the api-ms-win-crt-* sets and the versioned runtimes a program did not bring are folded into
  # (canonical_library_name in src/Process/ModuleLoader.cpp).
  windows_stub_flags(ucrtbase_stubs ucrtbase 0)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/ucrtbase.dll
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${ucrtbase_stubs} -Wno-unused-value -Wl,--image-base=0x180400000 -o ${WINDOWS_DIR}/ucrtbase.dll
            ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/ucrtbase.c ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/ucrtbase.def ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/ucrtbase.c ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/ucrtbase.def ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/format.inc
            ${CMAKE_SOURCE_DIR}/src/Windows/ucrtbase/math.inc ${CMAKE_SOURCE_DIR}/src/Windows/libc_string.inc
            ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_HEADERS} ${CMAKE_SOURCE_DIR}/src/Windows/stubs/ucrtbase.inc ${WINDOWS_STUBS_C}
    COMMENT "Building ucrtbase.dll")
  # msvcrt.dll: Windows' C runtime of that name, built from the C runtime sources of src/Windows/msvcr90 (Wine's dlls/msvcrt with its musl math library)
  # with _MSVCR_VER=0, as Wine builds it (scripts/build-msvcr.sh). Programs look into its structures (FILE, threadlocinfo, the C++ exception records).
  file(GLOB_RECURSE _crt_sources ${CMAKE_SOURCE_DIR}/src/Windows/msvcr90/*)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/msvcrt.dll
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/build-msvcr.sh x86_64 ${WINDOWS_DIR} ${WINDOWS_DIR} msvcrt
    DEPENDS ${_crt_sources} ${CMAKE_SOURCE_DIR}/scripts/build-msvcr.sh ${CMAKE_SOURCE_DIR}/scripts/gen-msvcp-def.py ${WINDOWS_DIR}/libntdll.a
            ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_DIR}/advapi32.dll ${WINDOWS_DIR}/user32.dll
    COMMENT "Building msvcrt.dll")
  windows_stub_flags(advapi32_stubs advapi32 0)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/advapi32.dll
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${advapi32_stubs} -Wl,--image-base=0x180600000 -o ${WINDOWS_DIR}/advapi32.dll
            ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/advapi32.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/security.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/kbsec.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/lsa.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/scm.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/eventlog.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/etw.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/secext.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/crypt.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/cred.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/policy.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/lsa_ns.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/perf.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/misc.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/advapi32.def ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/advapi32.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/advapi32.def ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/registry.inc ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/registry2.inc ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/scm.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/eventlog.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/etw.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/secext.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/crypt.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/cred.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/policy.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/lsa_ns.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/perf.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/misc.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/security.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/kbsec.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/lsa.c ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/sddl2.inc ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/token.inc ${CMAKE_SOURCE_DIR}/src/Windows/advapi32/security.h ${CMAKE_SOURCE_DIR}/src/Windows/ntsec.h
            ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_HEADERS} ${CMAKE_SOURCE_DIR}/src/Windows/stubs/advapi32.inc ${WINDOWS_STUBS_C}
    COMMENT "Building advapi32.dll")
  windows_stub_flags(ws2_32_stubs ws2_32 0)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/ws2_32.dll
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${ws2_32_stubs} -Wl,--image-base=0x180800000 -o ${WINDOWS_DIR}/ws2_32.dll
            ${CMAKE_SOURCE_DIR}/src/Windows/ws2_32/ws2_32.c ${CMAKE_SOURCE_DIR}/src/Windows/ws2_32/ws2_32.def ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/ws2_32/ws2_32.c ${CMAKE_SOURCE_DIR}/src/Windows/ws2_32/ws2_32.def
            ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_HEADERS} ${CMAKE_SOURCE_DIR}/src/Windows/stubs/ws2_32.inc ${WINDOWS_STUBS_C}
    COMMENT "Building ws2_32.dll")
  # The other system libraries of Windows (user32.dll, gdi32.dll ...): files with every export in place, none of them implemented yet. They are only stubs (see above).
  set(WINDOWS_STUB_LIBRARIES user32 gdi32 shell32 ole32 oleaut32 comctl32 comdlg32 rpcrt4 shlwapi winmm version imm32 secur32 crypt32 bcrypt ncrypt userenv setupapi iphlpapi
      dbghelp psapi wininet winhttp wintrust netapi32 dwmapi uxtheme mswsock gdiplus msimg32 opengl32 glu32 dnsapi mpr wtsapi32 powrprof cfgmgr32 d3d9 d3d8 ddraw glide2x d3d11 d3d10core d3d10 d3d10_1 d3d12 dxgi dwrite shcore
      vulkan-1 avrt winspool wevtapi pdh wldap32 urlmon msi propsys hid usp10 winscard odbc32 xinput1_4 dsound dinput8 d2d1 d3dcompiler_47 lz32 oleacc oledlg credui ntdsapi samlib
      activeds normaliz sensapi authz rasapi32
      bcryptprimitives combase mfplat mf mfreadwrite mfsrcsnk dcomp uiautomationcore dhcpcsvc esent mmdevapi ndfapi tbs winusb cryptui bthprops xaudio2_9 xaudio2_8 shfolder msxml3 msxml6 cabinet opencl)
  # win32u.dll holds the system-call stubs of win32k (NtUser*, NtGdi*: src/Windows/win32u/services.inc).
  add_custom_command(OUTPUT ${WINDOWS_DIR}/win32u.dll
    COMMAND ${CMAKE_COMMAND} -E make_directory ${WINDOWS_DIR}
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} -Wl,--image-base=0x180900000 -o ${WINDOWS_DIR}/win32u.dll ${CMAKE_SOURCE_DIR}/src/Windows/win32u/win32u.c
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/win32u/win32u.c ${CMAKE_SOURCE_DIR}/src/Windows/win32u/services.inc ${WINDOWS_HEADERS}
    COMMENT "Building win32u.dll")
  # msvcp90.dll and msvcp80.dll, the C++ standard libraries of Visual C++ 2008 and 2005 (src/Windows/msvcp90, adapted from Wine): one set of sources built
  # twice by scripts/build-msvcp.sh, which also builds the 32-bit ones for SysWOW64 (scripts/build-wow64-dlls.sh).
  file(GLOB _msvcp_sources ${CMAKE_SOURCE_DIR}/src/Windows/msvcp90/* ${CMAKE_SOURCE_DIR}/src/Windows/msvcp90/compat/* ${CMAKE_SOURCE_DIR}/src/Windows/msvcp90/compat/wine/*)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/msvcp90.dll ${WINDOWS_DIR}/msvcp80.dll
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/build-msvcp.sh x86_64 ${WINDOWS_DIR} ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${_msvcp_sources} ${CMAKE_SOURCE_DIR}/scripts/build-msvcp.sh ${CMAKE_SOURCE_DIR}/scripts/gen-msvcp-def.py ${WINDOWS_DIR}/kernel32.dll
    COMMENT "Building msvcp90.dll and msvcp80.dll")
  # msvcr90.dll and msvcr80.dll, the C runtimes of Visual C++ 2008 and 2005 that msvcp90/msvcp80 and the programs of those compilers import
  # (src/Windows/msvcr90: Wine's dlls/msvcrt with its musl math library), built twice from one set of sources by scripts/build-msvcr.sh, as Wine does.
  file(GLOB_RECURSE _msvcr_sources ${CMAKE_SOURCE_DIR}/src/Windows/msvcr90/*)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/msvcr90.dll ${WINDOWS_DIR}/msvcr80.dll
    COMMAND ${CMAKE_SOURCE_DIR}/scripts/build-msvcr.sh x86_64 ${WINDOWS_DIR} ${WINDOWS_DIR}
    DEPENDS ${_msvcr_sources} ${CMAKE_SOURCE_DIR}/scripts/build-msvcr.sh ${CMAKE_SOURCE_DIR}/scripts/gen-msvcp-def.py ${WINDOWS_DIR}/libntdll.a
            ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_DIR}/advapi32.dll ${WINDOWS_DIR}/user32.dll
    COMMENT "Building msvcr90.dll and msvcr80.dll")
  set(WINDOWS_LIBRARIES ntdll kernel32 kernelbase ucrtbase msvcrt advapi32 ws2_32 win32u msvcr90 msvcr80 msvcp90 msvcp80 ${WINDOWS_STUB_LIBRARIES})
  set(_stub_image_base 0x180A00000)
  # shell32.dll uses the registry (advapi32) and the window system (user32); the string functions it shares with shlwapi are forwarders in shell32.def.
  set(WINDOWS_IMPORTS_shell32 advapi32 user32 ole32)
  set(WINDOWS_IMPORTS_shlwapi advapi32 oleaut32 user32)
  set(WINDOWS_IMPORTS_dxgi gdi32 user32)      # (the D3DKMT thunks, the display size and the window's device context)
  set(WINDOWS_IMPORTS_d3d12 gdi32)      # (the D3DKMT thunks of the kernel's Direct3D)
  set(WINDOWS_IMPORTS_d3d9 d3d12 gdi32 user32)      # (Direct3D 9 is a layer on d3d12.dll; gdi32 and user32 to put the picture into the window)
  set(WINDOWS_IMPORTS_d3d8 d3d9)      # (Direct3D 8 is a layer on d3d9.dll's interfaces)
  set(WINDOWS_IMPORTS_ddraw gdi32 user32 advapi32)      # (DirectDraw: the primary surface goes to the screen through GDI, the windows of the cooperative level, the registry of DllRegisterServer)
  set(WINDOWS_IMPORTS_glide2x gdi32 user32)      # (Glide 2.x over Direct3D 9, loaded at run time by its System32 path: docs/Glide.md)
  set(WINDOWS_IMPORTS_d3d11 d3d12 dxgi gdi32)      # (Direct3D 11 is a layer on d3d12.dll; dxgi for the adapter and the swap chain; gdi32 for D3DKMT forwarders)
  set(WINDOWS_IMPORTS_mfplat ole32 advapi32)      # (Media Foundation's platform: COM's allocator, PROPVARIANTs and class objects; the registry of transforms)
  set(WINDOWS_IMPORTS_mf mfplat ole32)      # (Media Foundation's pipeline is built from the platform's objects; COM's allocator, PROPVARIANTs and CoCreateInstance)
  set(WINDOWS_IMPORTS_mfreadwrite ole32 mfplat)      # (the source reader and sink writer are built from the platform's objects; mfsrcsnk.dll is loaded when a WAVE sink is wanted)
  set(WINDOWS_IMPORTS_mfsrcsnk ole32 mfplat)      # (the WAVE source and sink)
  set(WINDOWS_IMPORTS_d3d10 d3d10core dxgi)      # (Direct3D 10's device is d3d11.dll's, made through d3d10core.dll's D3D10CoreCreateDevice; dxgi for the adapter and swap chain)
  set(WINDOWS_IMPORTS_d3d10_1 d3d10core dxgi)
  set(WINDOWS_IMPORTS_d3d10core d3d11)      # (its D3D10CoreCreateDevice is a forwarder to d3d11.dll)
  set(WINDOWS_IMPORTS_shcore advapi32 ole32 win32u)      # (the registry, CoTaskMemAlloc, the DPI services of win32k)
  set(WINDOWS_IMPORTS_oleaut32 advapi32)      # (type library registration in the registry)
  set(WINDOWS_IMPORTS_imm32 win32u)      # (the services of win32k: input contexts, hot keys)
  set(WINDOWS_IMPORTS_user32 win32u gdi32)      # (the window manager of win32k: classes, windows, messages)
  set(WINDOWS_IMPORTS_opengl32 gdi32 user32 win32u)      # (pixel formats, SetDIBitsToDevice and glyphs of gdi32; WindowFromDC and the client size of user32; the D3DKMT services with the kernel's layout, src/Windows/dxcommon.h)
  set(WINDOWS_IMPORTS_glu32 opengl32 msvcrt)      # (GLU builds on OpenGL's commands and the current context; sin/cos/sqrt of its shared quadric vertices)
  set(WINDOWS_IMPORTS_vulkan-1 gdi32 user32)      # (the D3DKMT services of the kernel-mode Direct3D layer, the window size)
  set(WINDOWS_IMPORTS_opencl vulkan-1)      # (OpenCL computes through vulkan-1.dll's compute pipelines: src/OpenCL, docs/OpenCL.md)
  set(WINDOWS_IMPORTS_crypt32 advapi32 bcrypt)      # (DPAPI: the per-user key in the registry, AES and HMAC of bcrypt)
  set(WINDOWS_IMPORTS_ncrypt bcrypt crypt32)      # (the software key storage provider: bcrypt's keys, DPAPI for the stored ones)
  set(WINDOWS_IMPORTS_wintrust crypt32)      # (certificates: wintrust.dll imports crypt32.dll, as on Windows)
  set(WINDOWS_IMPORTS_secur32 advapi32)      # (GetUserNameExW: the user name of the token)
  set(WINDOWS_IMPORTS_gdiplus gdi32)      # (bitmap/DC transfers through BitBlt and DIB sections; device caps, clip boxes and the halftone palette)
  set(WINDOWS_IMPORTS_d2d1 msvcrt)      # (sin/cos/tan/sqrt/pow of the pure helper functions)
  set(WINDOWS_IMPORTS_mmdevapi ole32)      # (CoTaskMemAlloc for the strings, formats and property values it hands out)
  set(WINDOWS_IMPORTS_xaudio2_9 ole32)      # (CoTaskMemAlloc for the XAPOs' registration properties and formats)
  set(WINDOWS_IMPORTS_xaudio2_8 ole32)
  set(WINDOWS_IMPORTS_msxml3 oleaut32)      # (the strings of the XML document object model are BSTRs)
  set(WINDOWS_STUB_RESULT_d3dcompiler_47 0x80004001u)   # (E_NOTIMPL: there is no HLSL compiler here, and a D3DCompile that answers S_OK without code is a lie a caller crashes on)
  set(WINDOWS_STUB_RESULT_mfplat 0x80004001u)   # (E_NOTIMPL: an export of Media Foundation that is not implemented must not answer S_OK and leave its out-pointers unset)
  set(WINDOWS_STUB_RESULT_mf 0x80004001u)   # (E_NOTIMPL, as for mfplat)
  set(WINDOWS_STUB_RESULT_vulkan-1 0xFFFFFFF8u)   # (VK_ERROR_FEATURE_NOT_PRESENT for the exports that are not implemented)
  set(WINDOWS_STUB_RESULT_d2d1 0x80004001u)   # (E_NOTIMPL: a D2D1CreateFactory that answers S_OK leaves a null factory for the caller to crash on)
  set(WINDOWS_STUB_RESULT_d3d12 0x80004001u)   # (E_NOTIMPL: the remaining exports are HRESULT functions or PIX markers that return nothing; stubs/d3d12.inc gives 0 to the ones that return a value)
  set(WINDOWS_STUB_RESULT_dxgi 0x80004001u)   # (E_NOTIMPL: the remaining exports are HRESULT functions; stubs/dxgi.inc gives 0 to the ones that return a value)
  set(WINDOWS_STUB_RESULT_dwmapi 0x80004001u)   # (E_NOTIMPL: the remaining exports are HRESULT functions; stubs/dwmapi.inc gives 0 to the void one)
  set(WINDOWS_STUB_RESULT_gdiplus 6)   # (GpStatus::NotImplemented: a GdipCreate* that answers Ok leaves an unset handle for the caller to use)
  foreach(_library ${WINDOWS_STUB_LIBRARIES})
    if(DEFINED WINDOWS_STUB_RESULT_${_library})
      windows_stub_flags(_flags ${_library} ${WINDOWS_STUB_RESULT_${_library}})
    else()
      windows_stub_flags(_flags ${_library} 0)
    endif()
    # A library with code of its own (src/Windows/<dll>/<dll>.c and the .inc files next to it) is linked over kernel32.dll; the stubs fill in what it does not define yet.
    set(_own ${CMAKE_SOURCE_DIR}/src/Windows/${_library}/${_library}.c)
    set(_own_sources "")
    set(_own_depends "")
    set(_opencl_code "")
    set(_dll_name ${_library})
    if(_library STREQUAL "opencl")
      set(_dll_name "OpenCL")      # (the DLL's name on Windows, OpenCL.dll)
    endif()
    if(EXISTS ${_own})
      file(GLOB _own_incs ${CMAKE_SOURCE_DIR}/src/Windows/${_library}/*.inc ${CMAKE_SOURCE_DIR}/src/Windows/${_library}/*.h)
      if(_library STREQUAL "xaudio2_8")
        # (built from xaudio2_9's source)
        file(GLOB _xa_incs ${CMAKE_SOURCE_DIR}/src/Windows/xaudio2_9/*.c ${CMAKE_SOURCE_DIR}/src/Windows/xaudio2_9/*.inc)
        list(APPEND _own_incs ${_xa_incs})
      endif()
      if(_library STREQUAL "vulkan-1")
        # (the driver is shared with the Linux libvulkan: src/Vulkan, and the /dev/dxg header for its service numbers)
        file(GLOB _shared_incs ${CMAKE_SOURCE_DIR}/src/Vulkan/*.inc ${CMAKE_SOURCE_DIR}/src/Vulkan/*.h)
        list(APPEND _own_incs ${_shared_incs} ${CMAKE_SOURCE_DIR}/src/Process/DxgDevice.h)
      endif()
      if(_library STREQUAL "opencl")
        # (the OpenCL 1.2 runtime and its OpenCL C to SPIR-V compiler: src/OpenCL, shared with the Linux libOpenCL)
        file(GLOB _opencl_sources ${CMAKE_SOURCE_DIR}/src/OpenCL/clc.c ${CMAKE_SOURCE_DIR}/src/OpenCL/clc_emit.c)
        file(GLOB _opencl_incs ${CMAKE_SOURCE_DIR}/src/OpenCL/*.h ${CMAKE_SOURCE_DIR}/src/OpenCL/CL/*.h)
        list(APPEND _own_incs ${_opencl_incs})
        set(_opencl_code ${_opencl_sources})
      endif()
      set(_own_sources ${_own} ${_opencl_code} ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll)
      set(_own_depends ${_own} ${_own_incs} ${WINDOWS_DIR}/libntdll.a ${WINDOWS_DIR}/kernel32.dll ${WINDOWS_HEADERS})
      if(_library STREQUAL "ole32")
        # ole32.dll reads the class registry through advapi32.dll and includes mingw's headers (its interface definitions).
        list(APPEND _own_sources ${WINDOWS_DIR}/advapi32.dll)
        list(APPEND _own_depends ${WINDOWS_DIR}/advapi32.dll)
      endif()
      # Libraries this one imports besides kernel32.dll (a list in WINDOWS_IMPORTS_<dll>).
      foreach(_import ${WINDOWS_IMPORTS_${_library}})
        list(APPEND _own_sources ${WINDOWS_DIR}/${_import}.dll)
        list(APPEND _own_depends ${WINDOWS_DIR}/${_import}.dll)
      endforeach()
      if(_library STREQUAL "opengl32")
        # opengl32.dll's entry points are generated with the kernel's opcodes (scripts/gen-opengl.py): a stale DLL would send the old numbers.
        file(GLOB _gl_generated ${CMAKE_SOURCE_DIR}/src/OpenGl/generated/*.inc)
        list(APPEND _own_depends ${_gl_generated} ${CMAKE_SOURCE_DIR}/src/OpenGl/GlClient.h ${CMAKE_SOURCE_DIR}/src/OpenGl/GlStream.hpp ${CMAKE_SOURCE_DIR}/src/OpenGl/GlTransport.h)
      endif()
    endif()
    # <dll>.def: forwarders to other libraries, exports that the C code cannot spell, and the ordinals Windows gives the exports (scripts/sync-ordinals.py: a program may
    # import by number). A library that is only stubs may have one too.
    set(_own_def ${CMAKE_SOURCE_DIR}/src/Windows/${_library}/${_library}.def)
    if(EXISTS ${_own_def})
      list(APPEND _own_sources ${_own_def})
      list(APPEND _own_depends ${_own_def})
    endif()
    set(_stub_dep "")
    if(EXISTS ${CMAKE_SOURCE_DIR}/src/Windows/stubs/${_library}.inc)
      set(_stub_dep ${CMAKE_SOURCE_DIR}/src/Windows/stubs/${_library}.inc)
    endif()
    add_custom_command(OUTPUT ${WINDOWS_DIR}/${_dll_name}.dll
      COMMAND ${CMAKE_COMMAND} -E make_directory ${WINDOWS_DIR}
      COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS} ${_flags} -DSTUB_DLLMAIN -Wl,--image-base=${_stub_image_base} -o ${WINDOWS_DIR}/${_dll_name}.dll ${_own_sources}
      DEPENDS ${_stub_dep} ${WINDOWS_STUBS_C} ${_own_depends}
      COMMENT "Building ${_dll_name}.dll")
    math(EXPR _stub_image_base "${_stub_image_base}+0x100000" OUTPUT_FORMAT HEXADECIMAL)
  endforeach()
  set(WINDOWS_DLL_FILES "")
  foreach(_library ${WINDOWS_LIBRARIES})
    if(_library STREQUAL "opencl")
      list(APPEND WINDOWS_DLL_FILES ${WINDOWS_DIR}/OpenCL.dll)
    else()
      list(APPEND WINDOWS_DLL_FILES ${WINDOWS_DIR}/${_library}.dll)
    endif()
  endforeach()
  # cmd.exe (src/Windows/cmd): batch files and command lines, what %ComSpec% names. A program, not a library: it is linked against kernel32.dll alone.
  set(WINDOWS_DLL_FLAGS_PROGRAM ${WINDOWS_DLL_FLAGS})
  list(REMOVE_ITEM WINDOWS_DLL_FLAGS_PROGRAM -shared -Wl,--entry=DllMain)
  add_custom_command(OUTPUT ${WINDOWS_DIR}/cmd.exe
    COMMAND ${CMAKE_C_COMPILER} ${WINDOWS_DLL_FLAGS_PROGRAM} -Wl,--entry=cmd_main -Wl,--subsystem,console -o ${WINDOWS_DIR}/cmd.exe
            ${CMAKE_SOURCE_DIR}/src/Windows/cmd/cmd.c ${WINDOWS_DIR}/kernel32.dll
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Windows/cmd/cmd.c ${CMAKE_SOURCE_DIR}/src/Windows/cmd/batch.inc ${WINDOWS_DIR}/kernel32.dll
    COMMENT "Building cmd.exe")
  list(APPEND WINDOWS_DLL_FILES ${WINDOWS_DIR}/cmd.exe)
  add_custom_target(windows_dlls DEPENDS ${WINDOWS_DLL_FILES})
  if(TCOS_USERMODE_DEMO OR TCOS_WINE_TEST_PROGRAM)
    # The demo (and TCOS_WINE_TEST_PROGRAM, below) run on a RAM file system, not on the primary disk: they get copies of the libraries inside the build and write them to /Windows/Windows/System32 themselves.
    set(_demo_libraries_s ".section .rdata,\"dr\"\n.balign 16\n")
    set(_demo_libraries_table "")
    set(_demo_library_index 0)
    foreach(_library ${WINDOWS_LIBRARIES})
      set(_dll_name ${_library})
      if(_library STREQUAL "opencl")
        set(_dll_name "OpenCL")
      endif()
      string(APPEND _demo_libraries_s ".balign 16\ntcos_demo_library_${_demo_library_index}:\n.incbin \"${WINDOWS_DIR}/${_dll_name}.dll\"\ntcos_demo_library_${_demo_library_index}_end:\ntcos_demo_library_name_${_demo_library_index}:\n.asciz \"${_dll_name}.dll\"\n")
      string(APPEND _demo_libraries_table ".quad tcos_demo_library_name_${_demo_library_index}, tcos_demo_library_${_demo_library_index}, tcos_demo_library_${_demo_library_index}_end\n")
      math(EXPR _demo_library_index "${_demo_library_index}+1")
    endforeach()
    # (and cmd.exe, which programs find in System32 as %ComSpec%)
    string(APPEND _demo_libraries_s ".balign 16\ntcos_demo_library_${_demo_library_index}:\n.incbin \"${WINDOWS_DIR}/cmd.exe\"\ntcos_demo_library_${_demo_library_index}_end:\ntcos_demo_library_name_${_demo_library_index}:\n.asciz \"cmd.exe\"\n")
    string(APPEND _demo_libraries_table ".quad tcos_demo_library_name_${_demo_library_index}, tcos_demo_library_${_demo_library_index}, tcos_demo_library_${_demo_library_index}_end\n")
    math(EXPR _demo_library_index "${_demo_library_index}+1")
    string(APPEND _demo_libraries_s ".balign 8\n.global tcos_demo_libraries\ntcos_demo_libraries:\n${_demo_libraries_table}.global tcos_demo_library_count\ntcos_demo_library_count:\n.quad ${_demo_library_index}\n")
    file(WRITE ${WINDOWS_DIR}/demo_libraries.S "${_demo_libraries_s}")
    target_sources(BOOTX64 PRIVATE ${WINDOWS_DIR}/demo_libraries.S)
    set_source_files_properties(${WINDOWS_DIR}/demo_libraries.S PROPERTIES OBJECT_DEPENDS "${WINDOWS_DLL_FILES}")
  endif()
endif()

# libvulkan.a for Linux programs: the Vulkan driver vulkan-1.dll shares (src/Vulkan) over /dev/dxg (src/Linux/libvulkan, docs/Vulkan.md), one archive per CPU in
# linux/<cpu>/. Built with clang when there is one (`ninja linux_vulkan`); not part of the default build.
find_program(TCOS_LINUX_CC clang)
find_program(TCOS_LINUX_AR llvm-ar)
if(TCOS_LINUX_CC AND TCOS_LINUX_AR)
  file(GLOB _linux_vulkan_sources ${CMAKE_SOURCE_DIR}/src/Vulkan/*.inc ${CMAKE_SOURCE_DIR}/src/Vulkan/*.h)
  set(_linux_vulkan_cpus x86_64 aarch64 riscv64)
  set(_linux_vulkan_outputs "")
  foreach(_cpu ${_linux_vulkan_cpus})
    list(APPEND _linux_vulkan_outputs ${CMAKE_BINARY_DIR}/linux/${_cpu}/libvulkan.a)
  endforeach()
  add_custom_command(OUTPUT ${_linux_vulkan_outputs}
    COMMAND ${CMAKE_COMMAND} -E env CC=${TCOS_LINUX_CC} AR=${TCOS_LINUX_AR} ${CMAKE_SOURCE_DIR}/src/Linux/libvulkan/build.sh ${CMAKE_BINARY_DIR}/linux ${_linux_vulkan_cpus}
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Linux/libvulkan/libvulkan.c ${CMAKE_SOURCE_DIR}/src/Linux/libvulkan/build.sh ${CMAKE_SOURCE_DIR}/src/Process/DxgDevice.h ${_linux_vulkan_sources}
    COMMENT "Building libvulkan.a for Linux programs")
  add_custom_target(linux_vulkan DEPENDS ${_linux_vulkan_outputs})

  # libOpenCL.a and libOpenCL.so.1 for Linux programs: the OpenCL 1.2 runtime and compiler (src/OpenCL) over the Vulkan driver
  # (src/Linux/libopencl, docs/OpenCL.md), one archive per CPU in linux/<cpu>/. Built with clang when there is one (`ninja linux_opencl`).
  file(GLOB _linux_opencl_sources ${CMAKE_SOURCE_DIR}/src/OpenCL/*.c ${CMAKE_SOURCE_DIR}/src/OpenCL/*.h ${CMAKE_SOURCE_DIR}/src/OpenCL/CL/*.h)
  set(_linux_opencl_cpus x86_64 aarch64 riscv64)
  set(_linux_opencl_outputs "")
  foreach(_cpu ${_linux_opencl_cpus})
    list(APPEND _linux_opencl_outputs ${CMAKE_BINARY_DIR}/linux/${_cpu}/libOpenCL.a)
  endforeach()
  add_custom_command(OUTPUT ${_linux_opencl_outputs}
    COMMAND ${CMAKE_COMMAND} -E env CC=${TCOS_LINUX_CC} AR=${TCOS_LINUX_AR} ${CMAKE_SOURCE_DIR}/src/Linux/libopencl/build.sh ${CMAKE_BINARY_DIR}/linux ${_linux_opencl_cpus}
    DEPENDS ${CMAKE_SOURCE_DIR}/src/Linux/libopencl/libopencl.c ${CMAKE_SOURCE_DIR}/src/Linux/libopencl/build.sh ${CMAKE_SOURCE_DIR}/src/OpenCL/clc.c ${CMAKE_SOURCE_DIR}/src/OpenCL/clc_emit.c ${CMAKE_SOURCE_DIR}/src/OpenCL/opencl_core.c ${_linux_opencl_sources}
    COMMENT "Building libOpenCL for Linux programs")
  add_custom_target(linux_opencl DEPENDS ${_linux_opencl_outputs})
endif()

# An extra program for the demo to run (a static Linux x86-64 ELF, say a C program built with `gcc -static -no-pie`); its output and exit code are logged.
set(TCOS_USERMODE_DEMO_PROGRAM "" CACHE FILEPATH "An ELF or PE program the user-mode demo also runs")
if(TCOS_USERMODE_DEMO AND TCOS_USERMODE_DEMO_PROGRAM)
  file(WRITE ${CMAKE_BINARY_DIR}/demo_program.S
    ".section .rdata,\"dr\"\n.balign 16\n.global tcos_demo_program\ntcos_demo_program:\n.incbin \"${TCOS_USERMODE_DEMO_PROGRAM}\"\n.global tcos_demo_program_end\ntcos_demo_program_end:\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TCOS_USERMODE_DEMO_PROGRAM})
  target_sources(BOOTX64 PRIVATE ${CMAKE_BINARY_DIR}/demo_program.S)
  set_source_files_properties(${CMAKE_BINARY_DIR}/demo_program.S PROPERTIES OBJECT_DEPENDS ${TCOS_USERMODE_DEMO_PROGRAM})
  target_compile_definitions(BOOTX64 PRIVATE TCOS_USERMODE_DEMO_PROGRAM)
  # More files for C:\\Windows\\System32 (DLLs and programs the extra program uses, say): a ;-separated list.
  set(TCOS_USERMODE_DEMO_FILES "" CACHE STRING "Files the user-mode demo puts next to the extra program")
  set(_demo_files_s ".section .rdata,\"dr\"\n.balign 16\n")
  set(_demo_table "")
  set(_demo_index 0)
  foreach(_file ${TCOS_USERMODE_DEMO_FILES})
    get_filename_component(_name ${_file} NAME)
    string(APPEND _demo_files_s ".balign 16\ntcos_demo_file_${_demo_index}:\n.incbin \"${_file}\"\ntcos_demo_file_${_demo_index}_end:\ntcos_demo_name_${_demo_index}:\n.asciz \"${_name}\"\n")
    string(APPEND _demo_table ".quad tcos_demo_name_${_demo_index}, tcos_demo_file_${_demo_index}, tcos_demo_file_${_demo_index}_end\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_file})
    math(EXPR _demo_index "${_demo_index}+1")
  endforeach()
  string(APPEND _demo_files_s ".balign 8\n.global tcos_demo_files\ntcos_demo_files:\n${_demo_table}.global tcos_demo_file_count\ntcos_demo_file_count:\n.quad ${_demo_index}\n")
  file(WRITE ${CMAKE_BINARY_DIR}/demo_files.S "${_demo_files_s}")
  target_sources(BOOTX64 PRIVATE ${CMAKE_BINARY_DIR}/demo_files.S)
  set_source_files_properties(${CMAKE_BINARY_DIR}/demo_files.S PROPERTIES OBJECT_DEPENDS "${TCOS_USERMODE_DEMO_FILES}")
endif()
set(TCOS_GPU_BACKEND AUTO CACHE STRING "The 3D device on QEMU's virtio-gpu: AUTO (Venus - the host's Vulkan - when the device offers it and it does all virgl does, else virgl), VENUS (Venus whenever it works), VIRGL (never Venus)")
set_property(CACHE TCOS_GPU_BACKEND PROPERTY STRINGS AUTO VENUS VIRGL)
if(TCOS_GPU_BACKEND STREQUAL "VENUS")
  target_compile_definitions(BOOTX64 PRIVATE TCOS_GPU_BACKEND_VENUS)
elseif(TCOS_GPU_BACKEND STREQUAL "VIRGL")
  target_compile_definitions(BOOTX64 PRIVATE TCOS_GPU_BACKEND_VIRGL)
endif()
option(TCOS_INTEL_RENDER "Use the render engine of an Intel Gen9.5 display GPU for 3D and for the desktop (not yet run on real hardware; the CPU renderer is used if its self-test fails; -DTCOS_INTEL_RENDER=OFF keeps the CPU renderer)" ON)
if(TCOS_INTEL_RENDER)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_INTEL_RENDER)
endif()
# Drivers for hardware are on by default, also those that have not met the real hardware yet: they look for their device, give up with a line in the boot log when it does not
# answer as expected, and leave the work to the CPU or the firmware. Off are only those known to be unsafe, and each says why. (A build folder made earlier keeps the values in
# its CMakeCache.txt: give -D<option>=ON once, or delete that file.)
option(TCOS_AMD_UVD "Start the UVD 6 and VCE 3.4 video engines of a Radeon RX Vega M (Kaby Lake-G): decoding, and encoding H.264 (not yet run on a real card; it stays on the CPU if the self-test fails)" ON)
if(TCOS_AMD_UVD)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_AMD_UVD)
endif()
option(TCOS_AMD_VEGAM "Bring up the Radeon RX Vega M (Kaby Lake-G): memory controller and GART, interrupt ring, microcode through the SMC, graphics engine with compute queues, SDMA, and the display surface (not yet run on a real card)" ON)
if(TCOS_AMD_VEGAM)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_AMD_VEGAM)
endif()
option(TCOS_AMD_NATIVE "AMD Polaris / Vega M (DCE 11.2) that is not the boot display: POST, memory controller apertures, connectors, EDID and a mode set from scratch through the video BIOS's command tables (AmdSecondaryGpu). The read-only probe (chip, VRAM size, temperature) runs without it. Not yet run on a real card" ON)
if(TCOS_AMD_NATIVE)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_AMD_NATIVE)
endif()
option(TCOS_NVIDIA_NATIVE "NVIDIA, Tesla to Pascal: take the boot display over from the firmware (the mode stays, the screen shows a framebuffer of the OS's own in VRAM), POST the secondary cards the firmware left alone, and set modes on a secondary GF119 to Pascal card. The register values were compared with Linux 7.2's nouveau; not yet run on a real card. OFF: only the read-only parts (chip, VRAM size, temperature, connectors)" ON)
option(TCOS_NVIDIA_NATIVE_VOLTA "With TCOS_NVIDIA_NATIVE: Volta, Turing and GA10x too. OFF because it is known to be incomplete: the display's colour tables are not set up, so the picture may be black or have wrong colours" OFF)
if(TCOS_NVIDIA_NATIVE)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_NVIDIA_NATIVE)
  if(TCOS_NVIDIA_NATIVE_VOLTA)
    target_compile_definitions(BOOTX64 PRIVATE TCOS_NVIDIA_NATIVE_VOLTA)
  endif()
endif()
option(TCOS_INTEL_DGPU_NATIVE "Intel Arc Alchemist (DG2, display version 13) that is not the boot display: power wells, CDCLK, the SNPS PHY's MPLLB, DDI, transcoder, pipe and plane programmed from scratch, the surface in local memory behind GGTT entries, DP link training or HDMI (IntelSecondaryGpu). DG1 and Battlemage are refused. The read-only probe (chip, VRAM size, temperature) runs without it. Not yet run on a real card" ON)
if(TCOS_INTEL_DGPU_NATIVE)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_INTEL_DGPU_NATIVE)
endif()
# A program on the primary disk to start once the desktop is up (an OS path such as "/Windows/Program Files/Chromium/chrome.exe"), with its arguments (a ;-separated list):
# what it prints goes to the debug console. For trying a big program in QEMU without driving the desktop (see scripts/run-program.sh).
set(TCOS_INSTALLER_SELFTEST "" CACHE STRING "Install the system on the first disk the installer offers when the kernel is up: system or everything (tests/installer_qemu.sh)")
if(TCOS_INSTALLER_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_INSTALLER_SELFTEST=\"${TCOS_INSTALLER_SELFTEST}\"")
endif()
set(TCOS_APPMAN_SELFTEST "" CACHE STRING "An AppImage of AppMan's catalog for the kernel to install when it is up (tests/appman_qemu.sh)")
if(TCOS_APPMAN_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_APPMAN_SELFTEST=\"${TCOS_APPMAN_SELFTEST}\"")
endif()
set(TCOS_ASSISTANT_SELFTEST "" CACHE STRING "A model (smollm2:135m) for the Assistant to fetch and ask two questions when the kernel is up (tests/assistant_qemu.sh)")
option(TCOS_ASSISTANT_SELFTEST_CPU "With TCOS_ASSISTANT_SELFTEST: use only the processor" OFF)
set(TCOS_ASSISTANT_SELFTEST_MEMORY 0 CACHE STRING "With TCOS_ASSISTANT_SELFTEST: how many MB of the device's memory the model may take (less than it has: it is streamed); 0: automatic")
if(TCOS_ASSISTANT_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_ASSISTANT_SELFTEST=\"${TCOS_ASSISTANT_SELFTEST}\"" "TCOS_ASSISTANT_SELFTEST_MEMORY=${TCOS_ASSISTANT_SELFTEST_MEMORY}"
    "TCOS_ASSISTANT_SELFTEST_CPU=$<BOOL:${TCOS_ASSISTANT_SELFTEST_CPU}>")
endif()
set(TCOS_MAPS_SELFTEST "" CACHE STRING "A map of the catalog (hawaii) for Maps to fetch, show and search when the kernel is up (tests/maps_qemu.sh)")
if(TCOS_MAPS_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_MAPS_SELFTEST=\"${TCOS_MAPS_SELFTEST}\"")
endif()
set(TCOS_KNOWLEDGE_SELFTEST "" CACHE STRING "A library of the catalog (nhs.uk_en_medicines) for the Knowledge Base to fetch, search and show when the kernel is up (tests/knowledge_qemu.sh)")
if(TCOS_KNOWLEDGE_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_KNOWLEDGE_SELFTEST=\"${TCOS_KNOWLEDGE_SELFTEST}\"")
endif()
# H5P's core library is under the GPL 3 and not in this repository: Education shows H5P activities only in a build that finds it (scripts/make_h5p_core.py).
set(TCOS_H5P_CORE "${CMAKE_SOURCE_DIR}/build/h5p-core" CACHE PATH "The folder with H5P's core library (docs/Education.md); without it Education shows no H5P activities")
if(EXISTS "${TCOS_H5P_CORE}/js/h5p.js")
  file(GLOB_RECURSE TCOS_H5P_FILES CONFIGURE_DEPENDS "${TCOS_H5P_CORE}/*")
  add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/H5pCore.cpp"
    COMMAND "${CMAKE_SOURCE_DIR}/scripts/make_h5p_core.py" "${TCOS_H5P_CORE}" "${CMAKE_BINARY_DIR}/H5pCore.cpp"
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/make_h5p_core.py" ${TCOS_H5P_FILES} VERBATIM)
  target_sources(BOOTX64 PRIVATE "${CMAKE_BINARY_DIR}/H5pCore.cpp")
  message(STATUS "Education: with H5P's core library from ${TCOS_H5P_CORE}")
else()
  target_sources(BOOTX64 PRIVATE src/Education/H5pCoreNone.cpp)
  message(STATUS "Education: without H5P's core library (no ${TCOS_H5P_CORE})")
endif()
option(TCOS_BROWSER_SELFTEST "Open the web browser's test pages when the kernel is up and drive them with the mouse and keyboard (tests/browser_qemu.sh)" OFF)
if(TCOS_BROWSER_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_BROWSER_SELFTEST)
endif()
set(TCOS_EDUCATION_SELFTEST "" CACHE STRING "A channel of Kolibri (its id) for Education to add, download a part of and show when the kernel is up (tests/education_qemu.sh)")
if(TCOS_EDUCATION_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_EDUCATION_SELFTEST=\"${TCOS_EDUCATION_SELFTEST}\"")
endif()
option(TCOS_VIDEO_EDITOR_SELFTEST "Make a clip and a sound when the kernel is up, edit them in the Video Editor, play and export them (tests/video_editor_qemu.sh)" OFF)
if(TCOS_VIDEO_EDITOR_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_VIDEO_EDITOR_SELFTEST)
endif()
option(TCOS_PDF_SELFTEST "Open every PDF file of the Documents folder in the PDF Viewer when the kernel is up, and look through it (tests/pdf_qemu.sh)" OFF)
if(TCOS_PDF_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_PDF_SELFTEST)
endif()
set(TCOS_FILETRANSFER_SELFTEST "" CACHE STRING "A server address with user and password (sftp://alice:secret@10.0.2.2:2222/) for File Transfer to upload to and download from when the kernel is up (tests/filetransfer_qemu.sh)")
if(TCOS_FILETRANSFER_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_FILETRANSFER_SELFTEST=\"${TCOS_FILETRANSFER_SELFTEST}\"")
endif()
set(TCOS_VPN_SELFTEST "" CACHE STRING "The endpoint (10.0.2.2:51820) of tests/WireGuardTestServer for VPN Connections to import, connect to and send through when the kernel is up (tests/vpn_qemu.sh)")
if(TCOS_VPN_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_VPN_SELFTEST=\"${TCOS_VPN_SELFTEST}\"")
endif()
set(TCOS_WINGET_SELFTEST "" CACHE STRING "A package of winget's catalog for the kernel to install and remove when it is up (tests/winget_qemu.sh)")
if(TCOS_WINGET_SELFTEST)
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_WINGET_SELFTEST=\"${TCOS_WINGET_SELFTEST}\"")
endif()
set(TCOS_WINGET_SELFTEST_RUN OFF CACHE BOOL "After installing TCOS_WINGET_SELFTEST, start each Windows program the Start menu lists for it and say how it ends")
if(TCOS_WINGET_SELFTEST_RUN)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_WINGET_SELFTEST_RUN=1)
endif()
set(TCOS_WINGET_SELFTEST_RUN_ARGUMENTS "" CACHE STRING "The arguments the installed programs are started with (|-separated)")
target_compile_definitions(BOOTX64 PRIVATE "TCOS_WINGET_SELFTEST_RUN_ARGUMENTS=\"${TCOS_WINGET_SELFTEST_RUN_ARGUMENTS}\"")
option(TCOS_WINGET_SELFTEST_KEEP "Leave the package of TCOS_WINGET_SELFTEST installed (to read its files out of the image afterwards)" OFF)
if(TCOS_WINGET_SELFTEST_KEEP)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_WINGET_SELFTEST_KEEP=1)
endif()
set(TCOS_DISPLAY_ROTATION "" CACHE STRING "Turn the primary monitor by this many degrees clockwise at boot (0, 90, 180 or 270; testing display rotation)")
if(NOT TCOS_DISPLAY_ROTATION STREQUAL "")
  if(NOT TCOS_DISPLAY_ROTATION MATCHES "^(0|90|180|270)$")
    message(FATAL_ERROR "TCOS_DISPLAY_ROTATION must be 0, 90, 180 or 270")
  endif()
  target_compile_definitions(BOOTX64 PRIVATE TCOS_DISPLAY_ROTATION=${TCOS_DISPLAY_ROTATION})
endif()
set(TCOS_AUTORUN "" CACHE STRING "A program on the primary disk to start when the desktop is up")
set(TCOS_AUTORUN_ARGUMENTS "" CACHE STRING "Its arguments (;-separated)")
set(TCOS_AUTORUN_ENVIRONMENT "" CACHE STRING "More environment variables for it (;-separated NAME=value)")
option(TCOS_TRACE_SERVICE_FAILURES "Say every NT service of a Windows program that answers an error status on the debug console (for finding out why a program gives up)" OFF)
if(TCOS_TRACE_SERVICE_FAILURES)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_TRACE_SERVICE_FAILURES)
endif()
option(TCOS_AUTORUN_ELEVATED "Start it with the elevated form of the user's token (a Windows program run as administrator, as the App Manager runs a setup program)" OFF)
if(TCOS_AUTORUN)
  if(TCOS_AUTORUN_ELEVATED)
    target_compile_definitions(BOOTX64 PRIVATE TCOS_AUTORUN_ELEVATED)
  endif()
  string(REPLACE ";" "\\037" _autorun_arguments "${TCOS_AUTORUN_ARGUMENTS}")      # (octal: a hex escape would take the letters a-f that begin the next argument)
  string(REPLACE ";" "\\037" _autorun_environment "${TCOS_AUTORUN_ENVIRONMENT}")
  target_compile_definitions(BOOTX64 PRIVATE "TCOS_AUTORUN=\"${TCOS_AUTORUN}\"" "TCOS_AUTORUN_ARGUMENTS=\"${_autorun_arguments}\"" "TCOS_AUTORUN_ENVIRONMENT=\"${_autorun_environment}\"")
endif()
option(TCOS_INTEL_WIFI "Start the Intel Wireless-AC 9000 series card (firmware from /firmware, initialisation, hardware address and channels; no scanning or joining yet; not yet run on a real card)" ON)
if(TCOS_INTEL_WIFI)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_INTEL_WIFI)
endif()
option(TCOS_WIFI_CHIPS "Start the chip drivers of the Wi-Fi adapters found (Intel 7000/8000/AX200/AX210/BE200, Realtek, MediaTek, Qualcomm, Broadcom): identification, firmware from /firmware as far as each family goes; they do not join networks; not yet run on real adapters" ON)
if(TCOS_WIFI_CHIPS)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_WIFI_CHIPS)
endif()
option(TCOS_IOMMU "Use the IOMMU (AMD-Vi, VT-d) to keep devices out of memory that is not meant for them (docs/Iommu.md); OFF turns it off, so devices reach all memory" ON)
if(TCOS_IOMMU)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_IOMMU)
endif()
option(TCOS_AMD_NPU "Start an AMD NPU (Ryzen AI) with the firmware the system comes with, or one in /Linux/lib/firmware/amdnpu; on XDNA 2 (Ryzen AI 300 and Max) the assistant's matrices are then multiplied on it (docs/AmdNpu.md); not yet run on a real NPU" ON)
if(TCOS_AMD_NPU)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_AMD_NPU)
endif()
option(TCOS_INTEL_NPU "Start the Intel NPU (Meteor Lake and later) with the firmware the system comes with, or one in /Linux/lib/firmware/intel/vpu: power-up, MMU, firmware boot, interrupt by MSI, and on Meteor, Arrow and Lunar Lake the assistant's matrices multiplied on it, if a test of the compiled programs gives right results; not yet run on a real NPU" ON)
if(TCOS_INTEL_NPU)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_INTEL_NPU)
endif()
option(TCOS_POWER "Power management: Intel hardware P-states / SpeedStep under a profile that follows the battery, MWAIT idle states, thermal throttling and shutdown at the critical temperature; not yet run on a real machine" ON)
if(TCOS_POWER)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_POWER)
endif()
option(TCOS_SDCARD "Drive the SD card slot of a Realtek card reader (RTS525A, PCI 10EC:525A): a card put in becomes a removable storage device; not yet run on a real machine" ON)
if(TCOS_SDCARD)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_SDCARD)
endif()
option(TCOS_TPM "Talk to the TPM 2.0 the firmware presents (CRB through the ACPI TPM2 table, or the FIFO interface at 0xFED40000): Startup, its random numbers added to the seed of the system's generator (and its source when the CPU and the hypervisor give none); not yet run on a real machine" ON)
if(TCOS_TPM)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_TPM)
endif()
option(TCOS_ISH "Start the Intel Integrated Sensor Hub (PCI 8086:9D35 / A135): resets its IPC, brings up ISHTP and the HID client, adds the sensors to the sensor hub; not yet run on a real machine" ON)
if(TCOS_ISH)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_ISH)
endif()
option(TCOS_AMD_SFH "Start the AMD Sensor Fusion Hub (PCI 1022:15E4 / 164A, Ryzen laptops): enables the sensors the MP2 reports and adds them to the sensor hub; register layout checked against Linux's amd_sfh, not yet run on a real machine" ON)
if(TCOS_AMD_SFH)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_AMD_SFH)
endif()
option(TCOS_BLUETOOTH "Start the Bluetooth controllers on the USB ports (Intel firmware from /firmware/ibt-*.sfi, bring-up, events; nothing is scanned or paired; not yet run on a real controller)" ON)
if(TCOS_BLUETOOTH)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_BLUETOOTH)
endif()
option(TCOS_THUNDERBOLT "Start the Thunderbolt / USB4 host interface: Thunderbolt 3 controllers through their firmware connection manager, USB4 ones (Intel Tiger Lake and later, AMD, any USB4 host) with the software connection manager - USB 3 and display tunnels at once, PCIe only for devices the user allows; also turns on TCOS_ACPI_EVENTS; run on an AMD USB4 controller with nothing plugged in, not yet with a device" ON)
option(TCOS_THUNDERBOLT_START_FIRMWARE "With TCOS_THUNDERBOLT: start the controller's connection manager firmware if the BIOS did not (resets the controller's CPU through the upstream port's vendor registers). OFF as in Linux (start_icm), which does this only when the user asks for it" OFF)
option(TCOS_ACPI_EVENTS "Handle ACPI events: the power button, the sleep button and the lid, the embedded controller's events, the SCI through the I/O APIC (implied by TCOS_THUNDERBOLT; not yet run on a real machine)" ON)
if(TCOS_ACPI_EVENTS OR TCOS_THUNDERBOLT)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_ACPI_EVENTS)
endif()
option(TCOS_THUNDERBOLT_RUNTIME_PM "With TCOS_THUNDERBOLT: put the controller in D3hot after half a minute without devices or another host, and wake it by the ACPI event the tables name (polled). OFF: it saves power, and a machine whose wake event does not come would not notice what is plugged in" OFF)
if(TCOS_THUNDERBOLT)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_THUNDERBOLT)
  if(TCOS_THUNDERBOLT_RUNTIME_PM)
    target_compile_definitions(BOOTX64 PRIVATE TCOS_THUNDERBOLT_RUNTIME_PM)
  endif()
  if(TCOS_THUNDERBOLT_START_FIRMWARE)
    target_compile_definitions(BOOTX64 PRIVATE TCOS_THUNDERBOLT_START_FIRMWARE)
  endif()
endif()
option(TCOS_SELFTESTS "Run the boot-time self-checks and demos of every subsystem" OFF)
option(TCOS_STORAGE_POLLED "Storage drivers poll for completions instead of using interrupts (broken MSI, testing)" OFF)
if(TCOS_STORAGE_POLLED)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_STORAGE_POLLED)
endif()
if(TCOS_SELFTESTS)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_SELFTESTS)
endif()

if(TCOS_DEBUG_WAIT_SECS GREATER 0)
  target_compile_definitions(BOOTX64 PRIVATE TCOS_DEBUG_WAIT=${TCOS_DEBUG_WAIT_SECS})
endif()

target_link_options(BOOTX64 PRIVATE
  -nostdlib -static
  -Wl,--subsystem,10          # EFI application
  -Wl,-e,efi_main
  -Wl,--file-alignment,0x200
  -Wl,--section-alignment,0x1000
  -Wl,--image-base,0x400000
  -Wl,--dynamicbase           # emit .reloc; firmware relocates the image
)
target_link_libraries(BOOTX64 PRIVATE gcc)
# Keep the debug symbols out of the boot image: QEMU's folder-backed FAT drive rejects it when it is larger than 516 MiB,
# and the linked image with DWARF is about 540 MB. BOOTX64.debug has the symbols for gdb; BOOTX64.efi is stripped and
# carries a GNU debug link to it.
add_custom_command(TARGET BOOTX64 POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:BOOTX64> $<TARGET_FILE_DIR:BOOTX64>/BOOTX64.debug
  COMMAND ${CMAKE_OBJCOPY} --strip-debug $<TARGET_FILE:BOOTX64>
  COMMAND ${CMAKE_OBJCOPY} --add-gnu-debuglink=$<TARGET_FILE_DIR:BOOTX64>/BOOTX64.debug $<TARGET_FILE:BOOTX64>
  COMMENT "Splitting debug symbols (BOOTX64.debug)"
  VERBATIM)

# ---------------------------------------------------------------------------
# ESP directory + QEMU targets
# ---------------------------------------------------------------------------
set(ESP_DIR ${CMAKE_BINARY_DIR}/esp)
add_custom_target(esp ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory ${ESP_DIR}/EFI/BOOT
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:BOOTX64> ${ESP_DIR}/EFI/BOOT/BOOTX64.EFI
  # Microcode the OS loads from /firmware (see firmware/README.md; AMD's and Intel's license files travel with it)
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/firmware ${ESP_DIR}/firmware
  DEPENDS BOOTX64
  COMMENT "Assembling ESP directory"
)

# The primary disk image: a FAT32 volume with what belongs on the root volume of an installed system (today the Windows libraries in /Windows/Windows/System32). It is
# filled by the OS's own FAT driver (tools/PrimaryImage.cpp, built for this machine). An image that exists keeps its files, so the disk the OS writes to survives builds;
# the listed files are put on it again each time. Write it to a disk or a USB stick, or let the run targets attach it.
set(TCOS_PRIMARY_IMAGE ${CMAKE_BINARY_DIR}/primary.img)
# (10 GiB: room for the applications the App Manager installs. The file is sparse - it takes the space of what is written to it. An image that exists
# keeps its files; one smaller than this is grown, see scripts/make-primary-image.sh.)
set(TCOS_PRIMARY_IMAGE_SIZE 10G CACHE STRING "Size of the primary disk image")
# A build folder from before the 10 GiB default has the old 256 MiB cached, which large packages (Google Chrome's is 140 MB) do not fit on.
if(TCOS_PRIMARY_IMAGE_SIZE STREQUAL "256M")
  set(TCOS_PRIMARY_IMAGE_SIZE 10G CACHE STRING "Size of the primary disk image" FORCE)
endif()
# (mkfs.fat lives in an sbin folder, which is often not on an ordinary user's PATH)
find_program(MKFS_FAT mkfs.fat PATHS /usr/sbin /sbin /usr/local/sbin)
find_program(TCOS_HOST_CXX NAMES c++ g++ clang++)
if(TCOS_ARCH STREQUAL "x86_64" AND MKFS_FAT AND TCOS_HOST_CXX)
  set(_primary_tool ${CMAKE_BINARY_DIR}/tools/primary_image)
  file(GLOB _primary_tool_sources ${CMAKE_SOURCE_DIR}/src/FileSystem/Fat/*.cpp ${CMAKE_SOURCE_DIR}/src/FileSystem/Fat/*.hpp)
  set(_primary_tool_inputs ${CMAKE_SOURCE_DIR}/tools/PrimaryImage.cpp ${CMAKE_SOURCE_DIR}/tests/KernelStubs.cpp ${CMAKE_SOURCE_DIR}/src/Kernel/Sync.cpp
      ${CMAKE_SOURCE_DIR}/src/FileSystem/FileSystemTypes.cpp ${CMAKE_SOURCE_DIR}/src/FileSystem/DiscardBatch.cpp ${_primary_tool_sources})
  list(FILTER _primary_tool_inputs EXCLUDE REGEX "\\.hpp$")
  add_custom_command(OUTPUT ${_primary_tool}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/tools
    COMMAND ${TCOS_HOST_CXX} -std=c++20 -O1 -I ${CMAKE_SOURCE_DIR}/src -o ${_primary_tool} ${_primary_tool_inputs}
    DEPENDS ${_primary_tool_inputs} ${CMAKE_SOURCE_DIR}/src/FileSystem/Fat/FatFileSystem.hpp
    COMMENT "Building the primary image tool")
  set(_system32 /Windows/Windows/System32)
  set(_system32_files "")
  foreach(_library ${WINDOWS_LIBRARIES})
    set(_dll_name ${_library})
    if(_library STREQUAL "opencl")
      set(_dll_name "OpenCL")
    endif()
    list(APPEND _system32_files file:${_system32}/${_dll_name}.dll=${WINDOWS_DIR}/${_dll_name}.dll)
  endforeach()
  list(APPEND _system32_files file:${_system32}/cmd.exe=${WINDOWS_DIR}/cmd.exe)
  # The libraries of 32-bit programs (C:\\Windows\\SysWOW64, see docs/Wow64.md): the same sources built for i386, where there is a compiler for that.
  find_program(TCOS_WOW64_CC i686-w64-mingw32-gcc)
  # (the same list, in the order of building, is LIBRARIES in scripts/build-wow64-dlls.sh)
  set(WOW64_LIBRARIES ntdll kernel32 kernelbase ucrtbase msvcp90 msvcp80 advapi32 win32u gdi32 user32 comctl32 version oleaut32 ole32 shlwapi shcore shell32 msvcrt msvcr90 msvcr80
      rpcrt4 secur32 bcrypt crypt32 ncrypt userenv setupapi iphlpapi psapi wininet winhttp wintrust netapi32 dwmapi uxtheme mswsock gdiplus msimg32 opengl32 glu32 dnsapi mpr wtsapi32 powrprof cfgmgr32 d3d9 d3d8 ddraw glide2x d3d11 d3d10core d3d10 d3d10_1 d3d12 dxgi dwrite avrt winspool wevtapi pdh winmm dsound mmdevapi xaudio2_8 xaudio2_9 imm32 dbghelp wldap32 urlmon msi propsys hid usp10 winscard odbc32 xinput1_4 dinput8 d2d1 d3dcompiler_47 lz32 oleacc oledlg credui ntdsapi samlib activeds normaliz sensapi authz rasapi32 bcryptprimitives combase mfplat mf mfreadwrite mfsrcsnk dcomp uiautomationcore dhcpcsvc esent ndfapi tbs winusb cryptui bthprops comdlg32 ws2_32 shfolder msxml3 msxml6 cabinet)
  set(_wow64_outputs "")
  if(TCOS_WOW64_CC)
    set(WOW64_DIR ${CMAKE_BINARY_DIR}/windows32)
    foreach(_library ${WOW64_LIBRARIES})
      list(APPEND _wow64_outputs ${WOW64_DIR}/${_library}.dll)
      list(APPEND _system32_files file:/Windows/Windows/SysWOW64/${_library}.dll=${WOW64_DIR}/${_library}.dll)
    endforeach()
    # (and cmd.exe, which scripts/build-wow64-dlls.sh builds after the libraries: what a 32-bit program finds as C:\Windows\SysWOW64\cmd.exe)
    list(APPEND _wow64_outputs ${WOW64_DIR}/cmd.exe)
    list(APPEND _system32_files file:/Windows/Windows/SysWOW64/cmd.exe=${WOW64_DIR}/cmd.exe)
    set(_wow64_sources "")
    file(GLOB _wow64_shared ${CMAKE_SOURCE_DIR}/src/Windows/*.h ${CMAKE_SOURCE_DIR}/src/Windows/*.inc ${CMAKE_SOURCE_DIR}/src/Windows/stubs/stubs.c
         ${CMAKE_SOURCE_DIR}/scripts/gen-wow64-stubs.py ${CMAKE_SOURCE_DIR}/scripts/gen-wow64-def.py ${CMAKE_SOURCE_DIR}/scripts/gen-kernelbase-def.py)
    list(APPEND _wow64_sources ${_wow64_shared})
    # (opengl32.dll's entry points carry the kernel's GL opcodes, generated by scripts/gen-opengl.py: the 32-bit one must be made again when they change, as the
    # 64-bit one is, or it sends the old numbers and every GL call of a 32-bit program goes to the wrong command)
    file(GLOB _wow64_gl_generated ${CMAKE_SOURCE_DIR}/src/OpenGl/generated/*.inc)
    list(APPEND _wow64_sources ${_wow64_gl_generated} ${CMAKE_SOURCE_DIR}/src/OpenGl/GlClient.h ${CMAKE_SOURCE_DIR}/src/OpenGl/GlStream.hpp)
    foreach(_library ${WOW64_LIBRARIES} cmd)
      file(GLOB _wow64_library_sources ${CMAKE_SOURCE_DIR}/src/Windows/${_library}/* ${CMAKE_SOURCE_DIR}/src/Windows/stubs/${_library}.inc)
      list(APPEND _wow64_sources ${_wow64_library_sources})
    endforeach()
    add_custom_command(OUTPUT ${_wow64_outputs}
      COMMAND ${CMAKE_SOURCE_DIR}/scripts/build-wow64-dlls.sh ${WOW64_DIR}
      DEPENDS ${_wow64_sources} ${_msvcr_sources} ${_msvcp_sources} ${CMAKE_SOURCE_DIR}/scripts/build-wow64-dlls.sh ${CMAKE_SOURCE_DIR}/scripts/build-msvcr.sh
              ${CMAKE_SOURCE_DIR}/scripts/build-msvcp.sh ${CMAKE_SOURCE_DIR}/scripts/gen-msvcp-def.py
      COMMENT "Building the libraries of 32-bit programs (SysWOW64)")
    add_custom_target(windows_dlls32 DEPENDS ${_wow64_outputs})
    if(TCOS_WINE_TEST_PROGRAM)
      # TCOS_WINE_TEST_PROGRAM runs on a RAM file system: it gets C:\\Windows\\SysWOW64 too (the 32-bit libraries and cmd.exe), so that a test can start a
      # 32-bit program as on the disk image (ntdll's exception test looks at the registers of a 32-bit cmd.exe).
      set(_wow64_embed_s ".section .rdata,\"dr\"\n.balign 16\n")
      set(_wow64_embed_table "")
      set(_wow64_embed_index 0)
      foreach(_output ${_wow64_outputs})
        get_filename_component(_name ${_output} NAME)
        string(APPEND _wow64_embed_s ".balign 16\ntcos_wow64_file_${_wow64_embed_index}:\n.incbin \"${_output}\"\ntcos_wow64_file_${_wow64_embed_index}_end:\ntcos_wow64_name_${_wow64_embed_index}:\n.asciz \"${_name}\"\n")
        string(APPEND _wow64_embed_table ".quad tcos_wow64_name_${_wow64_embed_index}, tcos_wow64_file_${_wow64_embed_index}, tcos_wow64_file_${_wow64_embed_index}_end\n")
        math(EXPR _wow64_embed_index "${_wow64_embed_index}+1")
      endforeach()
      string(APPEND _wow64_embed_s ".balign 8\n.global tcos_wow64_files\ntcos_wow64_files:\n${_wow64_embed_table}.global tcos_wow64_file_count\ntcos_wow64_file_count:\n.quad ${_wow64_embed_index}\n")
      file(WRITE ${WOW64_DIR}/wow64_files.S "${_wow64_embed_s}")
      target_sources(BOOTX64 PRIVATE ${WOW64_DIR}/wow64_files.S)
      set_source_files_properties(${WOW64_DIR}/wow64_files.S PROPERTIES OBJECT_DEPENDS "${_wow64_outputs}")
      target_compile_definitions(BOOTX64 PRIVATE TCOS_WINE_TEST_WOW64)
      add_dependencies(BOOTX64 windows_dlls32)
    endif()
  else()
    message(STATUS "No i686-w64-mingw32-gcc: the libraries of 32-bit Windows programs are not built")
  endif()
  # C:\\Windows\\WinSxS, the store of the system's side-by-side assemblies (docs/FileSystemLayout.md): the manifests of src/Windows/winsxs/manifests, each named
  # <directory name>.manifest, and the files they list in WinSxS/<directory name>. They are the Visual C++ 2005 and 2008 runtimes (Microsoft.VC80.CRT and
  # Microsoft.VC90.CRT): each file is the library of that name built above (msvcr80/90, msvcp80/90), amd64 from System32's build, x86 from SysWOW64's.
  file(GLOB _winsxs_manifests ${CMAKE_SOURCE_DIR}/src/Windows/winsxs/manifests/*.manifest)
  set(_winsxs_files "")      # (pairs "path under WinSxS=host file")
  foreach(_manifest ${_winsxs_manifests})
    get_filename_component(_manifest_name ${_manifest} NAME)
    string(REGEX REPLACE "\\.manifest$" "" _assembly ${_manifest_name})
    if(_assembly MATCHES "^amd64_")
      set(_runtime_dir ${WINDOWS_DIR})
      set(_runtime_libraries ${WINDOWS_LIBRARIES})
    elseif(_assembly MATCHES "^x86_" AND TCOS_WOW64_CC)
      set(_runtime_dir ${WOW64_DIR})
      set(_runtime_libraries ${WOW64_LIBRARIES})
    else()
      continue()
    endif()
    list(APPEND _winsxs_files "manifests/${_manifest_name}=${_manifest}")
    file(STRINGS ${_manifest} _manifest_files REGEX "<file name=\"[^\"]+\"")
    foreach(_line ${_manifest_files})
      string(REGEX REPLACE ".*<file name=\"([^\"]+)\".*" "\\1" _file ${_line})
      string(REGEX REPLACE "\\.dll$" "" _library ${_file})
      if(NOT _file MATCHES "\\.dll$" OR NOT _library IN_LIST _runtime_libraries)
        message(FATAL_ERROR "${_manifest} lists ${_file}, which is not a library this OS builds for that architecture")
      endif()
      list(APPEND _winsxs_files "${_assembly}/${_file}=${_runtime_dir}/${_file}")
    endforeach()
  endforeach()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_winsxs_manifests})
  foreach(_pair ${_winsxs_files})
    list(APPEND _system32_files file:/Windows/Windows/WinSxS/${_pair})
  endforeach()
  if(TCOS_WINE_TEST_PROGRAM)
    # (and on the RAM file system of TCOS_WINE_TEST_PROGRAM, as for SysWOW64: Wine's actctx test loads msvcr90.dll and msvcp90.dll from there)
    set(_winsxs_embed_s ".section .rdata,\"dr\"\n.balign 16\n")
    set(_winsxs_embed_table "")
    set(_winsxs_embed_index 0)
    set(_winsxs_sources "")
    foreach(_pair ${_winsxs_files})
      string(REGEX REPLACE "=.*" "" _path ${_pair})
      string(REGEX REPLACE "^[^=]*=" "" _source ${_pair})
      list(APPEND _winsxs_sources ${_source})
      string(APPEND _winsxs_embed_s ".balign 16\ntcos_winsxs_file_${_winsxs_embed_index}:\n.incbin \"${_source}\"\ntcos_winsxs_file_${_winsxs_embed_index}_end:\ntcos_winsxs_name_${_winsxs_embed_index}:\n.asciz \"${_path}\"\n")
      string(APPEND _winsxs_embed_table ".quad tcos_winsxs_name_${_winsxs_embed_index}, tcos_winsxs_file_${_winsxs_embed_index}, tcos_winsxs_file_${_winsxs_embed_index}_end\n")
      math(EXPR _winsxs_embed_index "${_winsxs_embed_index}+1")
    endforeach()
    string(APPEND _winsxs_embed_s ".balign 8\n.global tcos_winsxs_files\ntcos_winsxs_files:\n${_winsxs_embed_table}.global tcos_winsxs_file_count\ntcos_winsxs_file_count:\n.quad ${_winsxs_embed_index}\n")
    file(WRITE ${CMAKE_BINARY_DIR}/winsxs_files.S "${_winsxs_embed_s}")
    target_sources(BOOTX64 PRIVATE ${CMAKE_BINARY_DIR}/winsxs_files.S)
    set_source_files_properties(${CMAKE_BINARY_DIR}/winsxs_files.S PROPERTIES OBJECT_DEPENDS "${_winsxs_sources}")
    target_compile_definitions(BOOTX64 PRIVATE TCOS_WINE_TEST_WINSXS)
    add_dependencies(BOOTX64 windows_dlls)
  endif()
  add_custom_target(primary ALL
    COMMAND ${CMAKE_COMMAND} -E env MKFS_FAT=${MKFS_FAT}
            ${CMAKE_SOURCE_DIR}/scripts/make-primary-image.sh ${TCOS_PRIMARY_IMAGE} ${TCOS_PRIMARY_IMAGE_SIZE} ${_primary_tool}
           
            ${_system32_files}
    DEPENDS ${_primary_tool}
    COMMENT "Filling the primary disk image")
  add_dependencies(primary windows_dlls)
  if(TCOS_WOW64_CC)
    add_dependencies(primary windows_dlls32)
  endif()
  # A USB stick to start computers from and install the system with (docs/Installer.md): `cmake --build build --target usb-image` makes
  # tcos-usb.img, an installed system (GPT, EFI system partition, primary partition) made by the installer's own engine (tools/InstallImage.cpp)
  # from the ESP folder and the primary image. Write it to a stick with dd.
  set(TCOS_USB_IMAGE_SIZE 4G CACHE STRING "Size of the USB stick image (tcos-usb.img), at least 2G")
  set(_install_tool ${CMAKE_BINARY_DIR}/tools/install_image)
  file(GLOB _install_tool_sources ${CMAKE_SOURCE_DIR}/src/Install/*.cpp ${CMAKE_SOURCE_DIR}/src/FileSystem/Ram/*.cpp)
  set(_install_tool_inputs ${CMAKE_SOURCE_DIR}/tools/InstallImage.cpp ${CMAKE_SOURCE_DIR}/tests/KernelStubs.cpp ${CMAKE_SOURCE_DIR}/src/Kernel/Sync.cpp
      ${CMAKE_SOURCE_DIR}/src/Hardware/StorageDevice/Partition/PartitionScanner.cpp ${CMAKE_SOURCE_DIR}/src/FileSystem/FileSystemTypes.cpp
      ${CMAKE_SOURCE_DIR}/src/FileSystem/ChangeWatch.cpp ${CMAKE_SOURCE_DIR}/src/FileSystem/DiscardBatch.cpp ${_install_tool_sources} ${_primary_tool_sources})
  list(FILTER _install_tool_inputs EXCLUDE REGEX "\\.hpp$")
  add_custom_command(OUTPUT ${_install_tool}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/tools
    COMMAND ${TCOS_HOST_CXX} -std=c++20 -O1 -pthread -I ${CMAKE_SOURCE_DIR}/src -o ${_install_tool} ${_install_tool_inputs}
    DEPENDS ${_install_tool_inputs}
    COMMENT "Building the USB image tool")
  add_custom_target(install-image-tool DEPENDS ${_install_tool})      # (by itself: scripts/hil-run.py makes its own image with it)
  add_custom_target(usb-image
    COMMAND ${_install_tool} ${CMAKE_BINARY_DIR}/tcos-usb.img ${TCOS_USB_IMAGE_SIZE} ${ESP_DIR} ${TCOS_PRIMARY_IMAGE}
    DEPENDS ${_install_tool}
    COMMENT "Making the USB stick image tcos-usb.img")
  add_dependencies(usb-image esp primary install-image-tool)
elseif(TCOS_ARCH STREQUAL "x86_64")
  # The run targets attach this image as the root volume: without it the OS has nowhere to keep the registry, the system database or anything
  # else it writes, so a build that cannot make it is refused rather than booted with an empty disk.
  message(FATAL_ERROR "The primary disk image needs mkfs.fat (package dosfstools; found: ${MKFS_FAT}) and a host C++ compiler (found: ${TCOS_HOST_CXX})")
else()
  message(STATUS "No primary disk image: it is made for x86-64 builds only")
  add_custom_target(primary COMMAND ${CMAKE_COMMAND} -E touch ${TCOS_PRIMARY_IMAGE})
endif()

find_program(QEMU qemu-system-x86_64)
find_file(OVMF_CODE NAMES OVMF_CODE.4m.fd OVMF_CODE_4M.fd OVMF_CODE.fd
  PATHS /usr/share/edk2/x64 /usr/share/OVMF /usr/share/edk2-ovmf/x64 /usr/share/edk2/ovmf
        /usr/share/ovmf/x64 /usr/share/qemu)
find_file(OVMF_VARS NAMES OVMF_VARS.4m.fd OVMF_VARS_4M.fd OVMF_VARS.fd
  PATHS /usr/share/edk2/x64 /usr/share/OVMF /usr/share/edk2-ovmf/x64 /usr/share/edk2/ovmf
        /usr/share/ovmf/x64 /usr/share/qemu)

if(QEMU AND OVMF_CODE AND OVMF_VARS)
  # The host sound backend: PipeWire, else PulseAudio, ALSA or SDL, the first that this QEMU has and that works on this host (`none`
  # discards the sound). A backend QEMU was built with is not one the host runs: with -audiodev pipewire on a PulseAudio host QEMU ends at
  # once ("Could not create PipeWire context"). So each candidate is tried: a QEMU with no machine is started with it, stopped (-S), under
  # timeout(1). One that is still there after two seconds has opened the backend (timeout ends it and says 124); one that could not has
  # ended with an error by then. (timeout(1) and not execute_process's TIMEOUT, which left the QEMU running.) Without timeout(1) nothing is
  # tried and the first backend QEMU has is taken.
  # Override with -DQEMU_AUDIO_DRIVER=wav,path=... or any other -audiodev driver.
  if(NOT QEMU_AUDIO_DRIVER)
    execute_process(COMMAND ${QEMU} -audiodev help OUTPUT_VARIABLE QEMU_AUDIO_DRIVERS ERROR_QUIET)
    find_program(TCOS_TIMEOUT_PROGRAM timeout)
    set(QEMU_AUDIO_DRIVER none)
    foreach(driver pipewire pa alsa sdl)
      if(QEMU_AUDIO_DRIVERS MATCHES "(^|\n)${driver}(\n|$)")
        set(_audio_probe 124)
        if(TCOS_TIMEOUT_PROGRAM)
          execute_process(COMMAND ${TCOS_TIMEOUT_PROGRAM} -k 2 2 ${QEMU} -machine none -nodefaults -display none -S -audiodev ${driver},id=probe
            RESULT_VARIABLE _audio_probe OUTPUT_QUIET ERROR_QUIET)
        endif()
        if(_audio_probe EQUAL 124)      # (still running when the two seconds were over: the backend opened)
          set(QEMU_AUDIO_DRIVER ${driver})
          break()
        endif()
        message(STATUS "QEMU audio backend ${driver}: not usable on this host")
      endif()
    endforeach()
    set(QEMU_AUDIO_DRIVER ${QEMU_AUDIO_DRIVER} CACHE STRING "QEMU -audiodev driver for the guest's sound card")
  endif()
  message(STATUS "QEMU audio backend: ${QEMU_AUDIO_DRIVER}")
  # The ALSA backend without options: its poll mode is turned off. Through the ALSA plugin of PipeWire or PulseAudio the poll descriptor is
  # ready all the time, QEMU then asks the HD Audio codec for data some 160000 times a second, the codec takes each call for a starved
  # host and reads the guest's ring ever faster, and nearly all of it is thrown away as an overrun: the guest plays, the host hears silence.
  # Without poll mode QEMU's own 10 ms timer feeds the backend. (Give the options yourself to choose otherwise, e.g. alsa,out.try-poll=on.)
  set(QEMU_AUDIODEV ${QEMU_AUDIO_DRIVER})
  if(QEMU_AUDIODEV STREQUAL "alsa")
    set(QEMU_AUDIODEV alsa,out.try-poll=off,in.try-poll=off)
  endif()
  # A UNIX socket path is limited to 107 bytes: a long build directory (a deep worktree) gets its socket under /tmp.
  string(LENGTH "${CMAKE_BINARY_DIR}/qmp.sock" _qmp_length)
  if(_qmp_length GREATER 100)
    string(MD5 _qmp_hash "${CMAKE_BINARY_DIR}")
    set(TCOS_QMP_SOCKET /tmp/tcos-qmp-${_qmp_hash}.sock)
  else()
    set(TCOS_QMP_SOCKET ${CMAKE_BINARY_DIR}/qmp.sock)
  endif()
  # Without an accelerator QEMU emulates the CPU in software (TCG), which runs the OS 10-30 times slower than the
  # hardware does. Use KVM with the host CPU when this user can open /dev/kvm (-cpu host needs KVM, so both or neither).
  execute_process(COMMAND test -r /dev/kvm -a -w /dev/kvm RESULT_VARIABLE _kvm_unusable OUTPUT_QUIET ERROR_QUIET)
  if(NOT QEMU MATCHES "qemu-system-x86_64$")
    # (a wrapper such as the Wine test runner's: it enables KVM itself, and -enable-kvm and -accel cannot be combined)
    set(QEMU_ACCEL "")
  elseif(_kvm_unusable EQUAL 0)
    set(QEMU_ACCEL -accel kvm -cpu host)
    message(STATUS "QEMU: KVM available, the run and debug targets use -accel kvm -cpu host")
  else()
    set(QEMU_ACCEL "")
    message(STATUS "QEMU: /dev/kvm not usable, the run and debug targets emulate the CPU in software (slow)")
  endif()
  set(QEMU_COMMON
    ${QEMU} ${QEMU_ACCEL} -machine q35 -smp ${TCOS_SMP} -m 8G -netdev user,id=net0 -device virtio-net-pci,netdev=net0
    -rtc base=localtime  # the taskbar clock shows local time
    # An absolute pointer for the desktop (no click-to-grab; relative PS/2 grabbing is unreliable under Wayland).
    -device virtio-tablet-pci
    # Guest services: the host's entropy pool, a memory balloon (`balloon` in the monitor) and the crash notification.
    -device virtio-rng-pci -device virtio-balloon-pci -device pvpanic
    # An HD Audio controller with a duplex codec, played through the host's sound server (QEMU_AUDIO_DRIVER).
    -audiodev ${QEMU_AUDIODEV},id=snd0 -device ich9-intel-hda -device hda-duplex,audiodev=snd0
    -drive if=pflash,format=raw,readonly=on,file=${OVMF_CODE}
    -drive if=pflash,format=raw,file=${CMAKE_BINARY_DIR}/OVMF_VARS.fd
    -drive format=raw,file=fat:rw:${ESP_DIR}
    # The primary disk (the `primary` target makes it): the root volume, with the Windows libraries in /Windows/Windows/System32.
    -drive if=none,id=data,format=raw,file=${TCOS_PRIMARY_IMAGE} -device virtio-blk-pci,drive=data
    # OS debug output (port 0x402) goes to this terminal and debugcon.log.
    -chardev stdio,id=dbg,logfile=${CMAKE_BINARY_DIR}/debugcon.log,signal=off
    -device isa-debugcon,iobase=0x402,chardev=dbg
    -serial null
    # `scripts/qemu-status.py` asks this socket why the VM is paused.
    -qmp unix:${TCOS_QMP_SOCKET},server=on,wait=off
  )
  add_custom_target(vars
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OVMF_VARS} ${CMAKE_BINARY_DIR}/OVMF_VARS.fd
    COMMAND chmod u+w ${CMAKE_BINARY_DIR}/OVMF_VARS.fd)

  # `cmake --build build --target run`
  # The standard VGA card gets 64 MiB of video memory (the default 16 MiB leaves out the largest resolutions).
  set(QEMU_STD_VGA -vga none -device VGA,vgamem_mb=64)
  # The same with a virtio-gpu 3D device. With Venus (venus=on, blob=on and host memory for the mapped buffers) the kernel's 3D device draws through the
  # host's Vulkan, with no translation to OpenGL on the host; without it QEMU renders through the host's OpenGL (virgl). Venus is given whenever this QEMU
  # has it (TCOS_QEMU_VENUS=OFF leaves it out); run-virgl is the same machine with virgl only, to compare.
  # The window of the 3D device: QEMU's SDL window when this QEMU has it, else its GTK window. QEMU 10.0's GTK window (on X11 with an AMD GPU at least)
  # shows the firmware's and the boot console's pictures, but nothing once the guest scans out a 3D resource: the desktop never appears there, while the
  # same machine with SDL, or headless, shows it. (run-os.sh --display picks one.)
  execute_process(COMMAND ${QEMU} -display help OUTPUT_VARIABLE QEMU_DISPLAYS ERROR_QUIET)
  if(QEMU_DISPLAYS MATCHES "(^|\n)sdl(\n|$)")
    set(_qemu_gl_display "sdl,gl=on,show-cursor=off")
  else()
    set(_qemu_gl_display "gtk,gl=on,show-cursor=off,show-menubar=off")
  endif()
  set(TCOS_QEMU_GL_DISPLAY "${_qemu_gl_display}" CACHE STRING "QEMU -display of the run targets with the virtio-gpu 3D device (must have gl=on)")
  set(QEMU_VIRGL_GPU -vga none -device virtio-gpu-gl-pci -display ${TCOS_QEMU_GL_DISPLAY})
  # With Venus the desktop can be shown straight from the host GPU's memory (a blob scanout), which QEMU's GTK, egl-headless and D-Bus displays show; its SDL
  # window accepts the scanout and shows nothing (the window keeps the boot console's last picture). The guest cannot tell the displays apart, so it is told
  # with a fw_cfg file (hardware::QemuDisplay) when this display shows such a scanout; without it the frames are copied through the guest, which every
  # display shows. (scripts/qemu-run.py passes the file itself when it swaps the window for egl-headless.)
  set(QEMU_BLOB_SCANOUT_HINT)
  if(TCOS_QEMU_GL_DISPLAY MATCHES "^(gtk|egl-headless|dbus)(,|$)")
    set(QEMU_BLOB_SCANOUT_HINT -fw_cfg name=opt/org.theorycraftos/blob-scanout,string=1)
  endif()
  set(TCOS_QEMU_VENUS ON CACHE BOOL "Give QEMU's virtio-gpu-gl Venus (the host's Vulkan) in the run, run-gl and debug targets when this QEMU has it")
  set(TCOS_QEMU_HOSTMEM 2G CACHE STRING "Host memory of the Venus virtio-gpu (hostmem=): the window into which buffers and images are mapped")
  execute_process(COMMAND ${QEMU} -device virtio-gpu-gl-pci,help OUTPUT_VARIABLE QEMU_GL_PROPERTIES ERROR_QUIET)
  # QEMU runs Venus through virglrenderer's render server (it passes VIRGL_RENDERER_RENDER_SERVER), a separate program that some distributions package
  # apart from the library (Debian and Ubuntu: virgl-server). Without it virglrenderer still offers the Venus capset, but every Venus context fails to
  # start and the guest's first blob is refused: so Venus is only given when the server is there. (RENDER_SERVER_EXEC_PATH overrides its place, as it
  # does for virglrenderer.)
  if(DEFINED ENV{RENDER_SERVER_EXEC_PATH})
    set(VIRGL_RENDER_SERVER "$ENV{RENDER_SERVER_EXEC_PATH}")
    if(NOT EXISTS "${VIRGL_RENDER_SERVER}")
      set(VIRGL_RENDER_SERVER VIRGL_RENDER_SERVER-NOTFOUND)
    endif()
  else()
    find_program(VIRGL_RENDER_SERVER virgl_render_server PATHS /usr/libexec /usr/local/libexec /usr/lib /usr/lib64 /usr/lib/virglrenderer NO_DEFAULT_PATH)
  endif()
  if(TCOS_QEMU_VENUS AND QEMU_GL_PROPERTIES MATCHES "venus=" AND NOT VIRGL_RENDER_SERVER)
    message(WARNING "QEMU has Venus but virglrenderer's render server (virgl_render_server) is not installed, so the 3D device draws through virgl. "
                    "Install it for Venus (Debian and Ubuntu: sudo apt install virgl-server).")
  endif()
  if(TCOS_QEMU_VENUS AND QEMU_GL_PROPERTIES MATCHES "venus=" AND VIRGL_RENDER_SERVER)
    set(QEMU_GL_GPU -vga none -device virtio-gpu-gl-pci,venus=on,blob=on,hostmem=${TCOS_QEMU_HOSTMEM} -display ${TCOS_QEMU_GL_DISPLAY} ${QEMU_BLOB_SCANOUT_HINT})
    set(QEMU_GL_KIND "Venus (the host's Vulkan)")
  else()
    set(QEMU_GL_GPU ${QEMU_VIRGL_GPU})
    set(QEMU_GL_KIND "virgl (the host's OpenGL)")
    if(TCOS_QEMU_VENUS AND NOT QEMU_GL_PROPERTIES MATCHES "venus=")
      message(STATUS "QEMU's virtio-gpu-gl has no Venus: the 3D device draws through virgl")
    endif()
  endif()
  # `run` and `debug` use the 3D device when this QEMU has it (so the 3D test is accelerated), else standard VGA.
  execute_process(COMMAND ${QEMU} -device help OUTPUT_VARIABLE QEMU_DEVICES ERROR_QUIET)
  if(QEMU_DEVICES MATCHES "virtio-gpu-gl-pci")
    set(QEMU_DEFAULT_GPU ${QEMU_GL_GPU})
    message(STATUS "QEMU has virtio-gpu-gl: the run and debug targets use its 3D device with ${QEMU_GL_KIND} (run-virgl for virgl only, run-std for the standard VGA card)")
  else()
    set(QEMU_DEFAULT_GPU ${QEMU_STD_VGA})
  endif()
  add_custom_target(run COMMAND ${QEMU_COMMON} ${QEMU_DEFAULT_GPU}
    DEPENDS esp vars primary USES_TERMINAL)
  add_custom_target(run-std COMMAND ${QEMU_COMMON} ${QEMU_STD_VGA}
    DEPENDS esp vars primary USES_TERMINAL)
  add_custom_target(run-gl COMMAND ${QEMU_COMMON} ${QEMU_GL_GPU}
    DEPENDS esp vars primary USES_TERMINAL)
  add_custom_target(run-virgl COMMAND ${QEMU_COMMON} ${QEMU_VIRGL_GPU}
    DEPENDS esp vars primary USES_TERMINAL)
  # Starts the gdbstub on :2159 without halting; use with TCOS_DEBUG_WAIT.
  add_custom_target(debug COMMAND ${QEMU_COMMON} ${QEMU_DEFAULT_GPU} -gdb tcp:127.0.0.1:2159
    DEPENDS esp vars primary USES_TERMINAL)
  # Freeze the CPU at reset until gdb connects (-S).
  add_custom_target(debug-halted COMMAND ${QEMU_COMMON} ${QEMU_DEFAULT_GPU} -gdb tcp:127.0.0.1:2159 -S
    DEPENDS esp vars primary USES_TERMINAL)
  # The same machines for unattended runs: scripts/qemu-run.py reads each target's QEMU command from build/qemu/<target>.args, one argument
  # per line, and makes it headless (no window, no sound, the debug console to a file, its own QMP socket, the test-exit device).
  foreach(_qemu_target run run-std run-gl run-virgl)
    if(_qemu_target STREQUAL run)
      set(_qemu_gpu ${QEMU_DEFAULT_GPU})
    elseif(_qemu_target STREQUAL run-std)
      set(_qemu_gpu ${QEMU_STD_VGA})
    elseif(_qemu_target STREQUAL run-gl)
      set(_qemu_gpu ${QEMU_GL_GPU})
    else()
      set(_qemu_gpu ${QEMU_VIRGL_GPU})
    endif()
    string(JOIN "\n" _qemu_lines ${QEMU_COMMON} ${_qemu_gpu})
    file(WRITE ${CMAKE_BINARY_DIR}/qemu/${_qemu_target}.args "${_qemu_lines}\n")
  endforeach()
else()
  message(WARNING "qemu-system-x86_64 or OVMF firmware not found; run/debug targets disabled")
endif()
