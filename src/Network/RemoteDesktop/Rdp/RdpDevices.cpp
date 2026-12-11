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

#include "Network/RemoteDesktop/Rdp/RdpDevices.hpp"
#include "Hardware/Printer/IPrinter.hpp"
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint16_t kCapGeneral = 1, kCapPrinter = 2, kCapPort = 3, kCapDrive = 4, kCapSmartCard = 5;
constexpr uint32_t kGeneralVersion2 = 2, kPrinterVersion1 = 1, kPortVersion1 = 1, kDriveVersion2 = 2, kSmartCardVersion1 = 1;
constexpr uint32_t kExtendedDeviceRemove = 0x01, kExtendedUserLoggedOn = 0x04;
constexpr uint32_t kEnableAsyncIo = 0x01;
constexpr uint32_t kPrinterDefault = 0x02, kPrinterNetwork = 0x04, kPrinterXpsFormat = 0x10;

bool header(ByteBuffer* out, uint16_t component, uint16_t packet) { return out->put16(component) && out->put16(packet); }

// A UTF-16 string with its terminating zero.
bool utf16z(ByteBuffer* out, StringView text) { return util::append_utf16le(out, text) && out->put16(0); }

}  // namespace

struct RdpDevices::Job {
  explicit Job(allocators::IAllocator& allocator) : data(allocator) {}
  uint32_t file_id = 0;
  ByteBuffer data;
  bool overflow = false;
};

struct RdpDevices::Printer {
  explicit Printer(allocators::IAllocator& allocator) : jobs(allocator) {}
  uint32_t device_id = 0;
  SharedPointer<hardware::IPrinter> printer;
  bool accepted = true;
  bool xps = false;   // DR_PRN_USING_XPS came: jobs are XPS documents
  List<UniquePointer<Job>> jobs;
  uint32_t next_file = 1;
};

RdpDevices::RdpDevices(allocators::IAllocator& allocator, IChannelHost& host, filesystem::IFileSystem* files, StringView share_root, IRedirectedPrinters* printers,
                       StringView client_name)
    : allocator_(allocator), host_(host), files_(files), share_root_(share_root), printers_source_(printers), client_name_(client_name) {}

RdpDevices::~RdpDevices() = default;

bool RdpDevices::initialize() {
  if (files_) {
    // The drive is named after the folder ("Desktop").
    const uint64_t slash = share_root_.rfind('/');
    const StringView label = slash == StringView::npos ? share_root_ : share_root_.substr(slash + 1);
    IIoCompletions& completions = *this;
    drive_ = UniquePointer<RedirectedDrive>::make(allocator_, allocator_, *files_, share_root_, label.empty() ? StringView("Drive") : label, kDriveDeviceId, completions);
    if (!drive_ || !drive_->initialize()) [[unlikely]] return false;
  }
  if (ports_source_) {
    IIoCompletions& completions = *this;
    ports_ = UniquePointer<RedirectedPorts>::make(allocator_, allocator_, *ports_source_, kFirstPortId, completions);
    if (!ports_ || !ports_->initialize()) [[unlikely]] return false;
  }
  if (printers_source_) {
    const uint32_t count = printers_source_->printer_count();
    for (uint32_t i = 0; i < count && printer_count_ < kMaxPrinters; ++i) {
      SharedPointer<hardware::IPrinter> printer = printers_source_->printer(i);
      if (!printer) continue;
      const hardware::PrinterInfo& info = printer->info();
      if (!info.supports(hardware::PrinterLanguage::PostScript) && !info.supports(hardware::PrinterLanguage::Pcl)) continue;   // (no driver could print to it)
      UniquePointer<Printer> p = UniquePointer<Printer>::make(allocator_, allocator_);
      if (!p) [[unlikely]] return false;
      p->device_id = kFirstPrinterId + printer_count_;
      p->printer = util::move(printer);
      printers_[printer_count_++] = util::move(p);
    }
  }
  if (smart_card_manager_) {
    IIoCompletions& completions = *this;
    smart_card_ = UniquePointer<RdpSmartCard>::make(allocator_, allocator_, *smart_card_manager_, kSmartCardDeviceId, completions);
    if (!smart_card_) [[unlikely]] return false;
  }
  return true;
}

bool RdpDevices::fail(const char* why) { return host_.channel_fail(SessionError::Protocol, why); }

bool RdpDevices::send(ConstByteView pdu) { return static_id_ ? host_.send_channel(static_id_, pdu) : true; }

bool RdpDevices::channel_message(ConstByteView message) {
  // RDPDR_HEADER (2.2.1.1): Component, PacketId.
  ByteReader r(message);
  const uint16_t component = r.le16();
  const uint16_t packet = r.le16();
  if (!r.ok()) [[unlikely]] return fail("a device redirection PDU that is too short");
  if (component == kComponentPrinter) {
    // The cached printer configuration: this end keeps none (no CachedFieldsLen was announced), so there is nothing to update.
    if (packet == kPrinterCacheData) return true;
    if (packet == kPrinterUsingXps) {
      // DR_PRN_USING_XPS (MS-RDPEPC 2.2.2.2): PrinterId, Flags (unused). Only a printer announced with the XPS flag goes into XPS mode; one
      // that is not there any more is passed over.
      const uint32_t printer = r.le32();
      r.le32();
      if (!r.ok()) [[unlikely]] return fail("a printer XPS mode PDU that is too short");
      for (uint32_t i = 0; i < printer_count_; ++i)
        if (printers_[i]->device_id == printer && easy_print_) printers_[i]->xps = true;
      return true;
    }
    return fail("an unknown printer redirection PDU");
  }
  if (component != kComponentCore) [[unlikely]] return fail("a device redirection PDU of an unknown component");
  switch (packet) {
    case kServerAnnounce: {
      // DR_CORE_SERVER_ANNOUNCE_REQ (2.2.2.2): VersionMajor, VersionMinor, ClientId. The answer (2.2.2.3) gives the same id back, with the
      // version both ends speak; then the name.
      const uint16_t major = r.le16();
      const uint16_t minor = r.le16();
      const uint32_t id = r.le32();
      if (!r.ok() || major != 1) [[unlikely]] return fail("a device redirection announce that is not valid");
      server_minor_ = minor < kVersionMinor ? minor : kVersionMinor;
      client_id_ = id;
      announced_ = false;
      ByteBuffer pdu(allocator_);
      if (!header(&pdu, kComponentCore, kClientIdConfirm) || !pdu.put16(1) || !pdu.put16(server_minor_) || !pdu.put32(client_id_)) [[unlikely]]
        return host_.channel_fail(SessionError::OutOfMemory, StringView());
      return send(pdu.view()) && send_client_name();
    }
    case kServerCapability: return send_capabilities();   // (the server's capabilities change nothing this end does)
    case kClientIdConfirm: {
      // DR_CORE_SERVER_CLIENTID_CONFIRM (2.2.2.6): the version and the id the server settled on.
      r.le16();
      const uint16_t minor = r.le16();
      const uint32_t id = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a device redirection Client ID Confirm that is not valid");
      client_id_ = id;
      if (minor < kVersionMinor && minor < server_minor_) server_minor_ = minor;
      // A server before 1.5 sends no User Logged On: the devices go now.
      if (server_minor_ < 0x0005) return send_device_list();
      return true;
    }
    case kUserLoggedOn: return send_device_list();
    case kDeviceReply: {
      // DR_CORE_DEVICE_ANNOUNCE_RSP (2.2.2.1): DeviceId, ResultCode. A device the server turned down gets no requests.
      const uint32_t device = r.le32();
      const uint32_t result = r.le32();
      if (!r.ok()) [[unlikely]] return fail("a device redirection Device Reply that is not valid");
      if (drive_ && device == kDriveDeviceId) drive_accepted_ = result == 0;
      for (uint32_t i = 0; i < printer_count_; ++i)
        if (printers_[i]->device_id == device) printers_[i]->accepted = result == 0;
      if (ports_) ports_->accepted(device, result == 0);
      return true;
    }
    case kIoRequest: return handle_io(r.rest());
    default: return fail("an unknown device redirection PDU");
  }
}

bool RdpDevices::send_client_name() {
  // DR_CORE_CLIENT_NAME_REQ (2.2.2.4): UnicodeFlag, CodePage (0 for Unicode), ComputerNameLen (with the zero), ComputerName.
  ByteBuffer name(allocator_), pdu(allocator_);
  if (!utf16z(&name, client_name_.empty() ? StringView("TheoryCraftOS") : client_name_) || !header(&pdu, kComponentCore, kClientName) || !pdu.put32(1) ||
      !pdu.put32(0) || !pdu.put32(static_cast<uint32_t>(name.size())) || !pdu.append(name.view())) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(pdu.view());
}

bool RdpDevices::send_capabilities() {
  // DR_CORE_CAPABILITY_RSP (2.2.2.8): numCapabilities, Padding, then CAPABILITY_HEADER (CapabilityType, CapabilityLength, Version) and the body.
  ByteBuffer pdu(allocator_);
  const bool ports = ports_ && ports_->count() > 0;
  const uint16_t count = 1 + (printer_count_ > 0) + (drive_ ? 1 : 0) + (ports ? 1 : 0) + (smart_card_ ? 1 : 0);
  bool ok = header(&pdu, kComponentCore, kClientCapability) && pdu.put16(count) && pdu.put16(0);
  // GENERAL_CAPS_SET (2.2.2.7.1): osType, osVersion (both ignored), the protocol version, ioCode1 (every request kind), ioCode2, extendedPDU,
  // extraFlags1 (asynchronous I/O: notifications and locks wait), extraFlags2, SpecialTypeDeviceCap (the smart-card devices: 1 or 0).
  ok = ok && pdu.put16(kCapGeneral) && pdu.put16(44) && pdu.put32(kGeneralVersion2) && pdu.put32(0) && pdu.put32(0) && pdu.put16(1) && pdu.put16(server_minor_) &&
       pdu.put32(0x0000FFFF) && pdu.put32(0) && pdu.put32(kExtendedDeviceRemove | kExtendedUserLoggedOn) && pdu.put32(kEnableAsyncIo) && pdu.put32(0) &&
       pdu.put32(smart_card_ ? 1 : 0);
  if (printer_count_ > 0) ok = ok && pdu.put16(kCapPrinter) && pdu.put16(8) && pdu.put32(kPrinterVersion1);
  if (ports) ok = ok && pdu.put16(kCapPort) && pdu.put16(8) && pdu.put32(kPortVersion1);
  if (drive_) ok = ok && pdu.put16(kCapDrive) && pdu.put16(8) && pdu.put32(kDriveVersion2);
  if (smart_card_) ok = ok && pdu.put16(kCapSmartCard) && pdu.put16(8) && pdu.put32(kSmartCardVersion1);
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(pdu.view());
}

bool RdpDevices::send_device_list() {
  if (announced_) return true;
  announced_ = true;
  // DR_CORE_DEVICELIST_ANNOUNCE_REQ (2.2.2.9): DeviceCount, then DEVICE_ANNOUNCE (2.2.1.3): DeviceType, DeviceId, PreferredDosName (8 bytes of
  // ASCII, zero-padded), DeviceDataLength, DeviceData.
  ByteBuffer pdu(allocator_);
  bool ok = header(&pdu, kComponentCore, kDeviceListAnnounce) && pdu.put32((drive_ ? 1 : 0) + printer_count_ + (ports_ ? ports_->count() : 0) + (smart_card_ ? 1 : 0));
  auto dos_name = [&](StringView name) {
    uint8_t bytes[8] = {};
    uint32_t n = 0;
    for (char c : name) {
      if (n == 7) break;
      const uint8_t u = static_cast<uint8_t>(c);
      if (u > 0x20 && u < 0x7F && c != ':') bytes[n++] = static_cast<uint8_t>(static_cast<uint8_t>(c - 'a') < 26 ? c - 32 : c);
    }
    return pdu.append(ConstByteView(bytes, sizeof bytes));
  };
  if (drive_) {
    const uint64_t slash = share_root_.rfind('/');
    const StringView label = slash == StringView::npos ? share_root_ : share_root_.substr(slash + 1);
    ok = ok && pdu.put32(kDeviceFileSystem) && pdu.put32(kDriveDeviceId) && dos_name(label) && pdu.put32(0);
  }
  for (uint32_t i = 0; i < printer_count_; ++i) {
    Printer& p = *printers_[i];
    // DR_PRN_DEVICE_ANNOUNCE (2.2.2.1 of MS-RDPEPC): Flags, CodePage, PnPNameLen, DriverNameLen, PrintNameLen, CachedFieldsLen, the names.
    ByteBuffer driver(allocator_), name(allocator_), data(allocator_);
    const bool postscript = p.printer->info().supports(hardware::PrinterLanguage::PostScript);
    // (the class driver is still named for a server whose policy prefers a matching driver to Easy Print, MS-RDPEPC 2.2.2.1)
    const uint32_t flags = (i == 0 ? kPrinterDefault : 0) | (p.printer->ipv4_address() ? kPrinterNetwork : 0) | (easy_print_ ? kPrinterXpsFormat : 0);
    ok = ok && utf16z(&driver, postscript ? StringView("Microsoft PS Class Driver") : StringView("Microsoft PCL6 Class Driver")) && utf16z(&name, p.printer->name()) &&
         data.put32(flags) && data.put32(0) && data.put32(0) && data.put32(static_cast<uint32_t>(driver.size())) && data.put32(static_cast<uint32_t>(name.size())) &&
         data.put32(0) && data.append(driver.view()) && data.append(name.view());
    char dos[8] = {'P', 'R', 'N', static_cast<char>('1' + i % 9), 0};
    if (i >= 9) dos[3] = '1', dos[4] = static_cast<char>('0' + (i + 1) % 10), dos[5] = 0;
    ok = ok && pdu.put32(kDevicePrint) && pdu.put32(p.device_id) && dos_name(StringView(dos)) && pdu.put32(static_cast<uint32_t>(data.size())) && pdu.append(data.view());
  }
  if (smart_card_) ok = ok && pdu.put32(RdpSmartCard::kDeviceType) && pdu.put32(kSmartCardDeviceId) && dos_name(StringView("SCARD")) && pdu.put32(0);
  if (ports_) ok = ok && ports_->announce(&pdu);
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(pdu.view());
}

bool RdpDevices::complete(uint32_t device_id, uint32_t completion_id, uint32_t status, ConstByteView body) {
  // DR_DEVICE_IOCOMPLETION (2.2.1.5): DeviceId, CompletionId, IoStatus, then the function's response.
  ByteBuffer pdu(allocator_);
  if (!header(&pdu, kComponentCore, kIoCompletion) || !pdu.put32(device_id) || !pdu.put32(completion_id) || !pdu.put32(status) || !pdu.append(body)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(pdu.view());
}

bool RdpDevices::handle_io(ConstByteView body) {
  // DR_DEVICE_IOREQUEST (2.2.1.4): DeviceId, FileId, CompletionId, MajorFunction, MinorFunction.
  ByteReader r(body);
  DeviceIoRequest request;
  request.device_id = r.le32();
  request.file_id = r.le32();
  request.completion_id = r.le32();
  request.major = r.le32();
  request.minor = r.le32();
  if (!r.ok()) [[unlikely]] return fail("a device I/O request that is too short");
  request.body = r.rest();
  if (drive_ && request.device_id == kDriveDeviceId) return drive_->handle(request);
  if (smart_card_ && request.device_id == kSmartCardDeviceId) return smart_card_->handle(request);
  if (ports_ && ports_->owns(request.device_id)) return ports_->handle(request, host_.channel_now_ms());
  for (uint32_t i = 0; i < printer_count_; ++i)
    if (printers_[i]->device_id == request.device_id) return printer_io(*printers_[i], request);
  // A device that is not there (or not any more): STATUS_NO_SUCH_DEVICE.
  const uint8_t zeros[5] = {};
  return complete(request.device_id, request.completion_id, 0xC000000E, ConstByteView(zeros, sizeof zeros));
}

bool RdpDevices::xps_mode(uint32_t device_id) const {
  for (uint32_t i = 0; i < printer_count_; ++i)
    if (printers_[i]->device_id == device_id) return printers_[i]->xps;
  return false;
}

hardware::IPrinter* RdpDevices::xps_printer(uint32_t client_printer_id) {
  if (!easy_print_) return nullptr;
  for (uint32_t i = 0; i < printer_count_; ++i)
    if (printers_[i]->device_id == client_printer_id) return printers_[i]->printer.get();
  return nullptr;
}

uint32_t RdpDevices::print_job(Printer& printer, ConstByteView data) {
  if (!printer.xps || !easy_print_) {
    // A PRN file of the server's driver: what the printer reads already.
    if (!printer.printer->submit(data, "Remote Desktop")) return ntstatus::kPrintQueueFull;
    ++jobs_submitted_;
    return ntstatus::kSuccess;
  }
  // An XPS document (MS-RDPEPC 3.2.5.1.2), rendered here. (On the session's thread: a long document holds the session for as long as it renders.)
  uint32_t pages = 0;
  switch (easy_print_->print_xps(*printer.printer, data, "Remote Desktop", &pages)) {
    case EasyPrintResult::Printed: ++jobs_submitted_; return ntstatus::kSuccess;
    case EasyPrintResult::Empty: return ntstatus::kSuccess;   // (a document of no pages prints nothing, as on Windows)
    case EasyPrintResult::NotXps:
    case EasyPrintResult::Damaged: return ntstatus::kFileCorrupt;
    case EasyPrintResult::TooLarge: return ntstatus::kInsufficientResources;
    case EasyPrintResult::Unsupported: return ntstatus::kNotSupported;
    case EasyPrintResult::OutOfMemory: return ntstatus::kNoMemory;
    case EasyPrintResult::QueueFull: return ntstatus::kPrintQueueFull;
  }
  return ntstatus::kNotSupported;
}

bool RdpDevices::printer_io(Printer& printer, const DeviceIoRequest& request) {
  const uint8_t zeros[5] = {};
  auto find = [&](uint32_t file_id) -> Job* {
    for (UniquePointer<Job>& j : printer.jobs)
      if (j->file_id == file_id) return j.get();
    return nullptr;
  };
  switch (request.major) {
    case irp::kCreate: {
      // A job begins (DR_CREATE_RSP: FileId, Information FILE_OPENED).
      if (printer.jobs.count() >= 16) return complete(printer.device_id, request.completion_id, ntstatus::kTooManyOpenedFiles, ConstByteView(zeros, 5));
      UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
      if (!job) [[unlikely]] return complete(printer.device_id, request.completion_id, ntstatus::kNoMemory, ConstByteView(zeros, 5));
      while (printer.next_file == 0 || find(printer.next_file)) ++printer.next_file;
      job->file_id = printer.next_file++;
      const uint32_t id = job->file_id;
      if (!printer.jobs.push_back(util::move(job))) [[unlikely]] return complete(printer.device_id, request.completion_id, ntstatus::kNoMemory, ConstByteView(zeros, 5));
      const uint8_t reply[5] = {static_cast<uint8_t>(id), static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id >> 16), static_cast<uint8_t>(id >> 24), 1};
      return complete(printer.device_id, request.completion_id, ntstatus::kSuccess, ConstByteView(reply, sizeof reply));
    }
    case irp::kWrite: {
      // DR_WRITE_REQ: Length, Offset (a print job is a stream: ignored), Padding (20), WriteData. DR_WRITE_RSP: Length, Padding.
      ByteReader r(request.body);
      const uint32_t length = r.le32();
      r.le64();
      r.skip(20);
      const ConstByteView data = r.take(length);
      Job* job = find(request.file_id);
      uint32_t status = ntstatus::kSuccess;
      if (!r.ok()) [[unlikely]] status = ntstatus::kInvalidParameter;
      else if (!job) status = ntstatus::kInvalidHandle;
      else if (job->data.size() + data.size() > kMaxJob) job->overflow = true, status = ntstatus::kDiskFull;
      else if (!job->data.append(data)) [[unlikely]] status = ntstatus::kNoMemory;
      const uint32_t n = status == ntstatus::kSuccess ? length : 0;
      const uint8_t reply[5] = {static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n >> 16), static_cast<uint8_t>(n >> 24), 0};
      return complete(printer.device_id, request.completion_id, status, ConstByteView(reply, sizeof reply));
    }
    case irp::kClose: {
      // The job is done: it goes to the printer.
      uint32_t status = ntstatus::kInvalidHandle;
      for (uint64_t i = 0; i < printer.jobs.count(); ++i) {
        if (printer.jobs[i]->file_id != request.file_id) continue;
        Job& job = *printer.jobs[i];
        status = ntstatus::kSuccess;
        if (job.overflow) status = ntstatus::kDiskFull;
        else if (job.data.size() > 0) status = print_job(printer, job.data.view());
        (void)printer.jobs.remove_at(i);
        break;
      }
      return complete(printer.device_id, request.completion_id, status, ConstByteView(zeros, 5));
    }
    case irp::kFlushBuffers: return complete(printer.device_id, request.completion_id, ntstatus::kSuccess, ConstByteView(zeros, 5));
    default:
      // (reads, queries and controls mean nothing to a printer that is only written to)
      return complete(printer.device_id, request.completion_id, ntstatus::kInvalidDeviceRequest, ConstByteView(zeros, 4));
  }
}

bool RdpDevices::poll(uint64_t now_ms) {
  if (drive_ && !drive_->poll(now_ms)) return false;
  if (ports_ && !ports_->poll(now_ms)) return false;
  return smart_card_ ? smart_card_->poll(now_ms) : true;
}

}  // namespace network::remote::rdp
