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

// Device redirection (MS-RDPEFS), the static channel "rdpdr": this computer's devices offered to the remote computer.
//
// The server announces itself; this end answers with its version (1.12 at most), its name and its capabilities (general, and printer and
// drive for the devices it has), and once the user has logged on (or at the server's Client ID Confirm, for a server older than 1.5, which
// has no such PDU) lists its devices:
//
//   * the folder SessionSettings::share_desktop shares (filesystem::layout::kDesktop), as a drive named after it (RdpDrive.hpp has its
//     requests), only when the user turned that on;
//   * this computer's printers (SessionEnvironment::printers), each with the class driver of the language it reads (PostScript: "Microsoft
//     PS Class Driver"; PCL: "Microsoft PCL6 Class Driver"; a printer that reads neither is not offered). The server prints to it with the
//     driver: a create starts a job, writes add to it, and the close submits it to the printer (hardware::IPrinter::submit). With an Easy
//     Print driver (set_easy_print(), EasyPrint.hpp) each printer is announced with RDPDR_PRINTER_ANNOUNCE_FLAG_XPSFORMAT too: the server may
//     then print through its own XPS driver, which asks this computer's driver over MS-RDPEXPS (Rdp/RdpXps.hpp), and says so with
//     DR_PRN_USING_XPS; from then on the printer's jobs are XPS documents, rendered on close to what the printer reads, with the settings
//     their print tickets give (IEasyPrintDriver::print_xps). A job that cannot be rendered fails its close with the NTSTATUS that says why;
//   * with set_ports(), this computer's serial ports as COM1, COM2, ... and parallel ports as LPT1, ... (RdpSerial.hpp has their requests).
//
//   * this computer's smart-card readers (SessionEnvironment::smart_cards, set with set_smart_cards()), as the device "SCARD": the calls of
//     the remote computer's winscard go to the resource manager (MS-RDPESC, Rdp/RdpSmartCard.hpp).
//
#pragma once
#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDrive.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSerial.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSmartCard.hpp"
#include "Network/RemoteDesktop/Rdp/RdpXps.hpp"
#include "Utility/SharedPointer.hpp"

namespace network::remote {
class IRedirectedPrinters;
}

namespace hardware {
class IPrinter;
}

namespace network::remote::rdp {

class RdpDevices final : public IStaticChannel, public IXpsPrinters, private IIoCompletions {
 public:
  static constexpr uint16_t kComponentCore = 0x4472, kComponentPrinter = 0x5052;
  enum : uint16_t {
    kServerAnnounce = 0x496E, kClientIdConfirm = 0x4343, kClientName = 0x434E, kServerCapability = 0x5350, kClientCapability = 0x4350,
    kUserLoggedOn = 0x554C, kDeviceListAnnounce = 0x4441, kDeviceReply = 0x6472, kIoRequest = 0x4952, kIoCompletion = 0x4943, kDeviceListRemove = 0x444D,
    kPrinterCacheData = 0x5043, kPrinterUsingXps = 0x5543,
  };
  static constexpr uint32_t kDeviceFileSystem = 0x00000008, kDevicePrint = 0x00000004;
  static constexpr uint16_t kVersionMinor = 0x000C;
  static constexpr uint32_t kMaxPrinters = 16;
  static constexpr uint32_t kMaxJob = 128u << 20;
  static constexpr uint32_t kDriveDeviceId = 1, kFirstPrinterId = 2, kSmartCardDeviceId = 0x20, kFirstPortId = 0x40;

  // `files` (may be null: no drive) holds the folder `share_root`; `printers` (may be null) the printers to offer.
  RdpDevices(allocators::IAllocator& allocator, IChannelHost& host, filesystem::IFileSystem* files, StringView share_root, IRedirectedPrinters* printers,
             StringView client_name);
  ~RdpDevices();
  RdpDevices(const RdpDevices&) = delete;
  RdpDevices& operator=(const RdpDevices&) = delete;

  // The smart-card readers to offer (null: none). Before initialize().
  void set_smart_cards(smartcard::SmartCardManager* manager) { smart_card_manager_ = manager; }
  // The serial and parallel ports to offer (may be null: none); before initialize().
  void set_ports(IRedirectedPorts* ports) { ports_source_ = ports; }
  // The driver that renders XPS jobs (null: none, and no printer is announced for XPS); before initialize().
  void set_easy_print(IEasyPrintDriver* driver) { easy_print_ = driver; }
  bool offers_xps() const { return easy_print_ != nullptr && printer_count_ > 0; }
  [[nodiscard]] bool initialize();
  // Change notifications of the drive. False ends the session.
  bool poll(uint64_t now_ms);
  bool has_devices() const { return drive_ || printer_count_ > 0 || smart_card_ || (ports_ && ports_->count() > 0); }
  RdpSmartCard* smart_card() { return smart_card_.get(); }
  // Requests of the ports wait for time or the line: poll() soon (RedirectedPorts::kPollMs).
  bool ports_busy() const { return ports_ && ports_->busy(); }

  // For the tests and the status.
  bool announced() const { return announced_; }
  uint32_t printer_count() const { return printer_count_; }
  uint16_t server_minor() const { return server_minor_; }
  RedirectedDrive* drive() { return drive_.get(); }
  RedirectedPorts* ports() { return ports_.get(); }
  uint64_t jobs_submitted() const { return jobs_submitted_; }
  // The printer `device_id` is in XPS mode (the server sent DR_PRN_USING_XPS).
  bool xps_mode(uint32_t device_id) const;

  // IXpsPrinters: a printer announced for XPS.
  hardware::IPrinter* xps_printer(uint32_t client_printer_id) override;

  // IStaticChannel
  const char* channel_name() const override { return "rdpdr"; }
  uint32_t channel_options() const override { return kChannelOptionInitialized | kChannelOptionEncryptRdp; }
  void channel_joined(uint16_t id) override { static_id_ = id; }
  bool channel_message(ConstByteView message) override;

 private:
  struct Job;
  struct Printer;

  bool send(ConstByteView pdu);
  bool fail(const char* why);
  bool send_client_name();
  bool send_capabilities();
  bool send_device_list();
  bool handle_io(ConstByteView body);
  bool printer_io(Printer& printer, const DeviceIoRequest& request);
  // The NTSTATUS of closing a job: submitted as it is, or (XPS mode) rendered first.
  uint32_t print_job(Printer& printer, ConstByteView data);
  // IIoCompletions
  bool complete(uint32_t device_id, uint32_t completion_id, uint32_t status, ConstByteView body) override;

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  filesystem::IFileSystem* files_;
  StringView share_root_;
  IRedirectedPrinters* printers_source_;
  StringView client_name_;
  uint16_t static_id_ = 0;
  uint16_t server_minor_ = 0;
  uint32_t client_id_ = 0;
  bool announced_ = false;
  bool drive_accepted_ = false;
  UniquePointer<RedirectedDrive> drive_;
  UniquePointer<Printer> printers_[kMaxPrinters];
  uint32_t printer_count_ = 0;
  smartcard::SmartCardManager* smart_card_manager_ = nullptr;
  UniquePointer<RdpSmartCard> smart_card_;
  uint64_t jobs_submitted_ = 0;
  IRedirectedPorts* ports_source_ = nullptr;
  IEasyPrintDriver* easy_print_ = nullptr;
  UniquePointer<RedirectedPorts> ports_;
};

}  // namespace network::remote::rdp
