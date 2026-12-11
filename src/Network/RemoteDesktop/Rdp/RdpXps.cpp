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

#include "Network/RemoteDesktop/Rdp/RdpXps.hpp"
#include "Hardware/Printer/IPrinter.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace dm = document::xps::devmode;
namespace hr = document::xps::hresult;
namespace w32 = document::xps::win32;

namespace {

constexpr uint32_t kNoPrinter = 0x80070709;        // HRESULT_FROM_WIN32(ERROR_INVALID_PRINTER_NAME): no printer with that ClientPrinterId
constexpr uint32_t kNotBound = 0x80070006;         // HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE): no printer bound to the channel yet
constexpr uint32_t kNoInterface = 0x80070032;      // HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED): no user interface on this computer
constexpr uint32_t kBusy = 0x800700AA;             // HRESULT_FROM_WIN32(ERROR_BUSY): that dialog is open already
constexpr uint32_t kInsufficient = 0x8007007A;     // HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)
constexpr uint32_t kErrorBusy = 170;               // ERROR_BUSY
constexpr uint32_t kAllCaps = 36;                  // GET_ALL_DEV_CAPS_RSP: DeviceCapabilities indices 0 to DC_MEDIATYPES

bool header(ByteBuffer* out, uint32_t interface_id, uint32_t message_id) { return out->put32(interface_id) && out->put32(message_id); }

bool xml_document(ByteBuffer* out, ConstByteView xml) { return out->put32(static_cast<uint32_t>(xml.size())) && out->append(xml); }

// XML_DOCUMENT (2.2.5): cbXMLSize and that many bytes.
ConstByteView read_xml(ByteReader& in) {
  const uint32_t size = in.le32();
  return in.take(size);
}

// A DEVMODE blob: its size and its bytes (at most kMaxDevmode).
ConstByteView read_blob(ByteReader& in) {
  const uint32_t size = in.le32();
  if (size > XpsPrinting::kMaxDevmode) [[unlikely]] {
    (void)in.take(in.remaining() + 1);   // (fails the reader)
    return ConstByteView();
  }
  return in.take(size);
}

}  // namespace

XpsPrinting::XpsPrinting(allocators::IAllocator& allocator, IChannelHost& host, IXpsPrinters& printers, IEasyPrintDriver& driver, PrintPrompts* prompts)
    : allocator_(allocator), host_(host), printers_(printers), driver_(driver), prompts_(prompts) {}

XpsPrinting::~XpsPrinting() {
  // Questions still open go with the session.
  if (!prompts_) return;
  for (UniquePointer<Channel>& c : channels_) {
    if (!c) continue;
    for (Ui& ui : c->ui)
      if (ui.used && ui.prompt) prompts_->withdraw(ui.prompt);
  }
}

XpsPrinting::Channel* XpsPrinting::find(uint32_t channel_id) {
  for (UniquePointer<Channel>& c : channels_)
    if (c && c->id == channel_id) return c.get();
  return nullptr;
}

uint32_t XpsPrinting::channel_count() const {
  uint32_t n = 0;
  for (const UniquePointer<Channel>& c : channels_) n += c ? 1 : 0;
  return n;
}

uint32_t XpsPrinting::ui_count() const {
  uint32_t n = 0;
  for (const UniquePointer<Channel>& c : channels_)
    if (c)
      for (const Ui& ui : c->ui) n += ui.used;
  return n;
}

bool XpsPrinting::busy() const { return ui_count() > 0; }

hardware::IPrinter* XpsPrinting::printer_of(const Channel& channel) { return channel.bound ? printers_.xps_printer(channel.printer_id) : nullptr; }

bool XpsPrinting::send(DynamicChannels& channels, Channel& channel, ConstByteView message) {
  if (!channels.send(channel.id, message)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return true;
}

bool XpsPrinting::drop(DynamicChannels& channels, Channel& channel) {
  // (dvc_closed() forgets the channel and withdraws its questions)
  const uint32_t id = channel.id;
  if (!channels.close(id)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (Channel* still = find(id)) dvc_closed(channels, still->id);
  return true;
}

// --- the channels -------------------------------------------------------------------------------------------------------------------------

bool XpsPrinting::dvc_opened(DynamicChannels& channels, uint32_t channel_id) {
  const StringView name = channels.channel_name_of(channel_id);
  const bool driver = name.equals(kDriverName);
  if (!driver && !name.equals(kTicketName)) [[unlikely]] return false;
  for (UniquePointer<Channel>& c : channels_) {
    if (c) continue;
    c = UniquePointer<Channel>::make(allocator_);
    if (!c) [[unlikely]] return false;   // (refused: the server is told the channel could not be made)
    c->id = channel_id;
    c->driver = driver;
    return true;
  }
  return false;   // (kMaxChannels open: refused)
}

void XpsPrinting::dvc_closed(DynamicChannels&, uint32_t channel_id) {
  for (UniquePointer<Channel>& c : channels_) {
    if (!c || c->id != channel_id) continue;
    if (prompts_)
      for (Ui& ui : c->ui)
        if (ui.used && ui.prompt) prompts_->withdraw(ui.prompt);
    c = UniquePointer<Channel>();
    return;
  }
}

bool XpsPrinting::dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) {
  Channel* channel = find(channel_id);
  if (!channel) [[unlikely]] return true;   // (not one of these: nothing to say on it)
  ByteReader in(message);
  const uint32_t interface_id = in.le32();
  const uint32_t message_id = in.le32();
  if (!in.ok()) [[unlikely]] return drop(channels, *channel);
  if (interface_id != 0) {
    if (!callback_valid(*channel, interface_id)) [[unlikely]] return drop(channels, *channel);
    return callback_message(channels, *channel, interface_id, message_id, in);
  }
  // The main interface: only requests come on it (this end sends none there), so a message without a FunctionId answers nothing.
  const uint32_t function = in.le32();
  if (!in.ok() || channel->main_released) [[unlikely]] return drop(channels, *channel);
  if (function == exps::kRelease) {
    channel->main_released = true;   // (one-way: no reply)
    return true;
  }
  if (function == exps::kQueryInterface) {
    (void)in.take(16);   // the interface's GUID
    if (!in.ok()) [[unlikely]] return drop(channels, *channel);
    ByteBuffer reply(allocator_);
    if (!header(&reply, interface_id, message_id)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    return send(channels, *channel, reply.view());   // the failure QI_RSP: no NewInterfaceId
  }
  return channel->driver ? driver_request(channels, *channel, interface_id, message_id, function, in)
                         : ticket_request(channels, *channel, interface_id, message_id, function, in);
}

bool XpsPrinting::callback_valid(const Channel& channel, uint32_t interface_id) const {
  for (const uint32_t c : channel.callbacks)
    if (c == interface_id) return true;
  return false;
}

// --- the Printer Ticket Interface (2.2.3) ---------------------------------------------------------------------------------------------

bool XpsPrinting::ticket_request(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, uint32_t function, ByteReader& in) {
  ByteBuffer reply(allocator_);
  ByteBuffer out(allocator_);
  bool ok = header(&reply, interface_id, message_id);
  // The reply with an optional XML_DOCUMENT (is_null_flag, then the document when there is one) and the Result.
  auto optional_xml = [&](uint32_t result) {
    const bool present = result == hr::kOk || result == hr::kPtNoConflict || result == hr::kPtConflictResolved;
    ok = ok && reply.put8(present ? 0 : 1);
    if (present) ok = ok && xml_document(&reply, out.view());
    ok = ok && reply.put32(result);
  };
  hardware::IPrinter* printer = printer_of(channel);
  switch (function) {
    case exps::kGetSupportedVersions: {
      const uint32_t id = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      if (printers_.xps_printer(id)) ok = ok && reply.put32(1) && reply.put32(exps::kTicketVersion) && reply.put32(hr::kOk);
      else ok = ok && reply.put32(0) && reply.put32(kNoPrinter);
      break;
    }
    case exps::kBindPrinter: {
      const uint32_t id = in.le32();
      const uint32_t version = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      uint32_t result = hr::kOk;
      if (!printers_.xps_printer(id)) [[unlikely]] result = kNoPrinter;
      else if (version != exps::kTicketVersion) [[unlikely]] result = hr::kVersionNotSupported;
      if (result == hr::kOk) {
        channel.bound = true;
        channel.printer_id = id;
        ok = ok && reply.put32(exps::kBindNoSnapshot) && reply.put32(0) && reply.put32(1);   // Options, DevModeFlags, one namespace
        ok = ok && util::append_utf16le(&reply, document::xps::PrintDriver::device_namespace()) && reply.put16(0);
      } else {
        ok = ok && reply.put32(0) && reply.put32(0) && reply.put32(0);
      }
      ok = ok && reply.put32(result);
      break;
    }
    case exps::kQueryDeviceNamespace:
      if (!printer) [[unlikely]] {
        ok = ok && reply.put8(1) && reply.put32(kNotBound);
        break;
      }
      ok = ok && reply.put8(0) && util::append_utf16le(&reply, document::xps::PrintDriver::device_namespace()) && reply.put16(0) && reply.put32(hr::kOk);
      break;
    case exps::kTicketToDevmode: {
      const ConstByteView ticket = read_xml(in);
      const ConstByteView devmode = read_blob(in);
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      const uint32_t result = printer ? driver_.ticket_to_devmode(printer->info(), StringView(printer->name()), ticket, devmode, &out) : kNotBound;
      if (result == hr::kOk) ok = ok && reply.put32(static_cast<uint32_t>(out.size())) && reply.append(out.view());
      else ok = ok && reply.put32(0);
      ok = ok && reply.put32(result);
      break;
    }
    case exps::kDevmodeToTicket: {
      const ConstByteView devmode = read_blob(in);
      const ConstByteView ticket = read_xml(in);
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      optional_xml(printer ? driver_.devmode_to_ticket(printer->info(), devmode, ticket, &out) : kNotBound);
      break;
    }
    case exps::kPrintCaps:
      optional_xml(printer ? driver_.print_capabilities(printer->info(), ConstByteView(), &out) : kNotBound);
      break;
    case exps::kPrintCapsFromTicket: {
      const ConstByteView ticket = read_xml(in);
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      optional_xml(printer ? driver_.print_capabilities(printer->info(), ticket, &out) : kNotBound);
      break;
    }
    case exps::kValidateTicket: {
      const ConstByteView ticket = read_xml(in);
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      optional_xml(printer ? driver_.validate_ticket(printer->info(), ticket, &out) : kNotBound);
      break;
    }
    default:
      break;   // a function of a later version: the header alone says it is not supported
  }
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(channels, channel, reply.view());
}

// --- the Printer Driver Interface (2.2.4) ---------------------------------------------------------------------------------------------

bool XpsPrinting::document_properties(Channel& channel, uint32_t mode, uint32_t out_size, const DriverSettings& settings, bool cancelled, int32_t* value,
                                      uint32_t* error, ByteBuffer* devmode) {
  hardware::IPrinter* printer = printer_of(channel);
  *error = w32::kSuccess;
  devmode->clear();
  if (!printer) [[unlikely]] {
    *value = -1;
    *error = w32::kInvalidPrinterName;
    return true;
  }
  ByteBuffer full(allocator_);
  if (!driver_.write_devmode(printer->info(), StringView(printer->name()), settings, &full)) [[unlikely]] return false;
  const uint32_t size = static_cast<uint32_t>(full.size());
  if (mode == 0) {
    // The size of the DEVMODE (DocumentProperties with fMode 0); ERROR_INSUFFICIENT_BUFFER when the server's buffer is smaller (3.2.5.3.2.8).
    *value = static_cast<int32_t>(size);
    *error = out_size < size ? w32::kInsufficientBuffer : w32::kSuccess;
    return true;
  }
  *value = cancelled ? dm::kIdCancel : dm::kIdOk;
  if (!(mode & dm::kOutBuffer)) return true;
  if (size > out_size) {
    *value = -1;   // 0xFFFFFFFF
    *error = w32::kInsufficientBuffer;
    return true;
  }
  return devmode->append(full.view());
}

bool XpsPrinting::driver_request(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, uint32_t function, ByteReader& in) {
  // Before INIT_PRINTER_REQ nothing is taken: the request is ignored and the channel closed (3.2.5.3.1).
  if (!channel.bound && function != exps::kInitPrinter) [[unlikely]] return drop(channels, channel);
  ByteBuffer reply(allocator_);
  ByteBuffer out(allocator_);
  bool ok = header(&reply, interface_id, message_id);
  hardware::IPrinter* printer = printer_of(channel);
  switch (function) {
    case exps::kInitPrinter: {
      const uint32_t id = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      const bool known = printers_.xps_printer(id) != nullptr;
      if (known) channel.bound = true, channel.printer_id = id;
      ok = ok && reply.put32(known ? hr::kOk : kNoPrinter);
      break;
    }
    case exps::kGetAllDevCaps: {
      if (!printer) [[unlikely]] {
        ok = ok && reply.put32(0) && reply.put32(kNoPrinter);
        break;
      }
      const DriverSettings settings = driver_.defaults(printer->info());
      ok = ok && reply.put32(kAllCaps);
      for (uint16_t index = 0; index < kAllCaps && ok; ++index) {
        out.clear();
        int32_t value = driver_.device_capability(printer->info(), index, settings, &out);
        uint32_t error = w32::kSuccess;
        if (out.size() > 0xFFFF) [[unlikely]] {   // (numBytes is 16 bits: never with this driver's answers)
          value = -1;
          error = w32::kInsufficientBuffer;
          out.clear();
        }
        const uint16_t n = static_cast<uint16_t>(out.size());
        ok = ok && reply.put32(static_cast<uint32_t>(value)) && reply.put32(error) && reply.put16(n) && reply.append(out.view()) && reply.put16(n);
      }
      ok = ok && reply.put32(hr::kOk);
      break;
    }
    case exps::kConvertDevmode: {
      const uint32_t mode = in.le32();
      const ConstByteView devmode_in = read_blob(in);
      const ConstByteView devmode_out = read_blob(in);
      const uint32_t provided = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      uint32_t error = w32::kSuccess;
      const bool converted = printer && driver_.convert_devmode(printer->info(), StringView(printer->name()), mode, devmode_in, devmode_out, &out, &error);
      if (!printer) [[unlikely]] error = w32::kInvalidPrinterName;
      const uint32_t needed = converted ? static_cast<uint32_t>(out.size()) : 0;
      if (converted && needed <= provided) {
        ok = ok && reply.put32(needed) && reply.append(out.view()) && reply.put32(needed) && reply.put32(1) && reply.put32(w32::kSuccess);
      } else {
        if (converted) error = w32::kInsufficientBuffer;
        ok = ok && reply.put32(0) && reply.put32(needed) && reply.put32(0) && reply.put32(error);
      }
      ok = ok && reply.put32(hr::kOk);
      break;
    }
    case exps::kGetDeviceCap: {
      const ConstByteView devmode = read_blob(in);
      const uint16_t index = in.le16();
      const uint32_t capacity = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      if (!printer) [[unlikely]] {
        ok = ok && reply.put32(0xFFFFFFFF) && reply.put32(0) && reply.put32(kNoPrinter);
        break;
      }
      DriverSettings settings = driver_.defaults(printer->info());
      if (!devmode.empty()) (void)driver_.read_devmode(printer->info(), devmode, &settings);   // (one that is not valid: the defaults)
      // InputBufferSize 0: DeviceCapabilities with no output buffer, which gives the count.
      const int32_t value = driver_.device_capability(printer->info(), index, settings, capacity ? &out : nullptr);
      if (out.size() > capacity) {
        ok = ok && reply.put32(0xFFFFFFFF) && reply.put32(0) && reply.put32(kInsufficient);
        break;
      }
      ok = ok && reply.put32(static_cast<uint32_t>(value)) && reply.put32(static_cast<uint32_t>(out.size())) && reply.append(out.view()) && reply.put32(hr::kOk);
      break;
    }
    case exps::kDocProperties: {
      const uint32_t mode = in.le32();
      const uint64_t window = in.le64();
      const ConstByteView devmode = read_blob(in);
      const uint32_t out_size = in.le32();
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      if (mode & dm::kInPrompt) return start_ui(channels, channel, message_id, UiKind::SyncDocument, mode, window, devmode, out_size, 0, false);
      int32_t value = -1;
      uint32_t error = w32::kSuccess;
      DriverSettings settings;
      if (printer) settings = driver_.defaults(printer->info());
      if (printer && (mode & dm::kInBuffer) && !devmode.empty() && !driver_.read_devmode(printer->info(), devmode, &settings)) [[unlikely]] {
        error = w32::kInvalidParameter;   // DocumentProperties' answer to a DEVMODE that is not one: -1
      } else if (!document_properties(channel, mode, out_size, settings, false, &value, &error, &out)) [[unlikely]] {
        return host_.channel_fail(SessionError::OutOfMemory, StringView());
      }
      ok = ok && reply.put32(static_cast<uint32_t>(value)) && reply.put32(error) && reply.put32(static_cast<uint32_t>(out.size())) && reply.append(out.view()) &&
           reply.put32(hr::kOk);
      break;
    }
    case exps::kAsyncDocProperties:
    case exps::kAsyncPrinterProperties: {
      const bool document = function == exps::kAsyncDocProperties;
      uint32_t mode = 0, out_size = 0, flags = 0;
      ConstByteView devmode;
      if (document) mode = in.le32();
      else flags = in.le32();
      const uint64_t window = in.le64();
      if (document) {
        devmode = read_blob(in);
        out_size = in.le32();
      }
      const uint32_t count = in.le32();   // NumCallbacks: 1
      const uint32_t callback = in.le32();
      if (!in.ok() || count == 0 || callback == 0) [[unlikely]] return drop(channels, channel);
      // (further callbacks, which this version never sends, are not used)
      return start_ui(channels, channel, message_id, document ? UiKind::AsyncDocument : UiKind::PrinterProperties, mode, window, devmode, out_size, callback,
                      (flags & exps::kPrinterPropertiesNoPermission) != 0);
    }
    case exps::kCancelAsyncDocProperties: return cancel_ui(channels, channel, message_id, UiKind::AsyncDocument);
    case exps::kCancelAsyncPrinterProperties: return cancel_ui(channels, channel, message_id, UiKind::PrinterProperties);
    case exps::kMoveDocProperties: {
      const int32_t x = static_cast<int32_t>(in.le32());
      const int32_t y = static_cast<int32_t>(in.le32());
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      if (prompts_)
        for (Ui& ui : channel.ui)
          if (ui.used && ui.prompt && ui.kind != UiKind::PrinterProperties) prompts_->move(ui.prompt, x, y);
      ok = ok && reply.put32(hr::kOk);
      break;
    }
    case exps::kGetPdevAdjustment: {
      // MXDCOP_GET_PDEV_ADJUSTMENT: the XPS converter asks the driver to change its PDEV (its resolution, its image formats). Every input is
      // checked; this driver asks for no adjustment (it takes the XPS as the converter makes it, and renders each page at the ticket's
      // resolution), so the answer is the empty property list.
      (void)read_blob(in);
      const uint32_t in_size = in.le32();
      (void)in.take(in_size);
      const uint32_t properties = in.le32();
      for (uint32_t i = 0; i < properties && in.ok(); ++i) {
        const uint32_t type = in.le32();
        const uint32_t name_size = in.le32();
        (void)in.take(name_size);
        const uint32_t value_size = in.le32();
        (void)in.take(value_size);
        const bool sized = (type == exps::kPropertyInt32 && value_size == 4) || (type == exps::kPropertyInt64 && value_size == 8) ||
                           (type == exps::kPropertyByte && value_size == 1) || type == exps::kPropertyBuffer;
        if (!sized || (name_size & 1)) [[unlikely]] return drop(channels, channel);
      }
      if (!in.ok()) [[unlikely]] return drop(channels, channel);
      ok = ok && reply.put32(0) && reply.put32(hr::kOk);
      break;
    }
    default:
      break;   // a function of a later version: the header alone
  }
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(channels, channel, reply.view());
}

// --- the user interface (2.2.4.3, 3.2.5.3.3) ------------------------------------------------------------------------------------------

bool XpsPrinting::start_ui(DynamicChannels& channels, Channel& channel, uint32_t message_id, UiKind kind, uint32_t mode, uint64_t window,
                           ConstByteView devmode, uint32_t out_size, uint32_t callback, bool read_only) {
  hardware::IPrinter* printer = printer_of(channel);
  const bool sync = kind == UiKind::SyncDocument;
  // A callback the server gave is valid from now on (until it or this end releases it), whatever becomes of the request.
  if (!sync) {
    bool held = callback_valid(channel, callback);
    for (uint32_t& c : channel.callbacks) {
      if (held) break;
      if (c == 0) c = callback, held = true;
    }
    if (!held) [[unlikely]] return drop(channels, channel);   // (more callbacks than a server keeps open)
  }
  // The settings the dialog starts from.
  uint32_t result = hr::kOk;
  uint32_t error = w32::kSuccess;
  DriverSettings settings;
  if (!printer) [[unlikely]] {
    result = kNoPrinter;
    error = w32::kInvalidPrinterName;
  } else {
    settings = driver_.defaults(printer->info());
    if ((kind == UiKind::PrinterProperties || (mode & dm::kInBuffer)) && !devmode.empty() && !driver_.read_devmode(printer->info(), devmode, &settings))
        [[unlikely]] {
      result = hr::kInvalidArg;
      error = w32::kInvalidParameter;
    }
  }
  const bool prompt = kind == UiKind::PrinterProperties || (mode & dm::kInPrompt);
  Ui* slot = nullptr;
  if (result == hr::kOk) {
    for (Ui& ui : channel.ui) {
      const bool same = ui.used && (ui.kind == kind || (ui.kind != UiKind::PrinterProperties && kind != UiKind::PrinterProperties));
      if (same) result = kBusy, error = kErrorBusy;   // (one dialog of a kind at a time)
      if (!ui.used && !slot) slot = &ui;
    }
    if (result == hr::kOk && !slot) [[unlikely]] result = kBusy, error = kErrorBusy;
    if (result == hr::kOk && prompt && !prompts_) [[unlikely]] result = kNoInterface, error = w32::kNotSupported;
  }
  uint32_t prompt_id = 0;
  if (result == hr::kOk && prompt) {
    PrintPrompts::Prompt p;
    p.kind = kind == UiKind::PrinterProperties ? PrintPrompts::Kind::Printer : PrintPrompts::Kind::Document;
    p.printer = printer->info();
    const StringView name(printer->name());
    for (uint64_t i = 0; i < name.size() && i + 1 < sizeof p.printer_name; ++i) p.printer_name[i] = name[i];
    p.settings = settings;
    p.read_only = read_only;
    p.window = static_cast<uint32_t>(window);   // (the RemoteApp WindowId when RemoteApp runs; ignored otherwise)
    prompt_id = prompts_->ask(p);
    if (!prompt_id) [[unlikely]] result = kBusy, error = kErrorBusy;
  }
  if (result != hr::kOk) [[unlikely]] {
    ByteBuffer reply(allocator_);
    bool ok = header(&reply, 0, message_id);
    if (sync) {
      // DOC_PROPERTIES_RSP: DocumentProperties failed (-1) with its error.
      ok = ok && reply.put32(0xFFFFFFFF) && reply.put32(error) && reply.put32(0) && reply.put32(hr::kOk);
    } else {
      ok = ok && reply.put32(result);
    }
    if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    if (!send(channels, channel, reply.view())) [[unlikely]] return false;
    // The callback will not be called: released.
    return sync || release_callback(channels, channel, callback);
  }
  *slot = Ui();
  slot->used = true;
  slot->kind = kind;
  slot->prompt = prompt_id;
  slot->callback = callback;
  slot->request_message = message_id;
  slot->mode = mode;
  slot->out_size = out_size;
  slot->settings = settings;
  if (!sync) {
    ByteBuffer reply(allocator_);
    if (!header(&reply, 0, message_id) || !reply.put32(hr::kOk)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    if (!send(channels, channel, reply.view())) [[unlikely]] return false;
  }
  // No dialog to show (DocumentProperties without DM_IN_PROMPT): done at once.
  if (!prompt) return finish_ui(channels, channel, *slot, true, settings);
  return true;
}

bool XpsPrinting::finish_ui(DynamicChannels& channels, Channel& channel, Ui& ui, bool accepted, const DriverSettings& settings) {
  ui.prompt = 0;
  ui.settings = settings;
  ByteBuffer message(allocator_);
  ByteBuffer devmode(allocator_);
  int32_t value = 1;
  uint32_t error = w32::kSuccess;
  if (ui.kind != UiKind::PrinterProperties &&
      !document_properties(channel, ui.mode, ui.out_size, settings, !accepted, &value, &error, &devmode)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  bool ok = true;
  if (ui.kind == UiKind::SyncDocument) {
    // DOC_PROPERTIES_RSP, at last.
    ok = header(&message, 0, ui.request_message) && message.put32(static_cast<uint32_t>(value)) && message.put32(error) &&
         message.put32(static_cast<uint32_t>(devmode.size())) && message.append(devmode.view()) && message.put32(hr::kOk);
    ui = Ui();
    if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    return send(channels, channel, message.view());
  }
  // PRINTER_PROPS_CALLBACK_REQ (ReturnValue: PrinterProperties' TRUE) or DOC_PROPS_CALLBACK_REQ, on the server's callback interface.
  ui.callback_message = channel.next_message++;
  ok = header(&message, ui.callback, ui.callback_message) && message.put32(exps::kCallback) && message.put32(static_cast<uint32_t>(value)) &&
       message.put32(error);
  if (ui.kind == UiKind::AsyncDocument) ok = ok && message.put32(static_cast<uint32_t>(devmode.size())) && message.append(devmode.view());
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  ui.callback_sent = true;
  ui.sent_ms = host_.channel_now_ms();
  return send(channels, channel, message.view());
}

bool XpsPrinting::cancel_ui(DynamicChannels& channels, Channel& channel, uint32_t message_id, UiKind kind) {
  for (Ui& ui : channel.ui) {
    if (!ui.used || ui.kind != kind || ui.cancel_pending) continue;
    // The dialog closes as cancelled; the cancel is answered once the server has had the callback (4: the cancelled sequences).
    ui.cancel_pending = true;
    ui.cancel_message = message_id;
    if (ui.callback_sent) return true;   // (the user had answered already: that callback stands)
    if (ui.prompt && prompts_) prompts_->withdraw(ui.prompt);
    return finish_ui(channels, channel, ui, false, ui.settings);
  }
  // Nothing open: nothing to cancel.
  ByteBuffer reply(allocator_);
  if (!header(&reply, 0, message_id) || !reply.put32(hr::kOk)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(channels, channel, reply.view());
}

bool XpsPrinting::release_callback(DynamicChannels& channels, Channel& channel, uint32_t callback) {
  for (uint32_t& c : channel.callbacks)
    if (c == callback) c = 0;
  // IFACE_RELEASE: this end is done with the server's callback interface.
  ByteBuffer message(allocator_);
  if (!header(&message, callback, 0) || !message.put32(exps::kRelease)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(channels, channel, message.view());
}

bool XpsPrinting::callback_message(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, ByteReader& in) {
  for (Ui& ui : channel.ui) {
    if (!ui.used || !ui.callback_sent || ui.callback != interface_id || ui.callback_message != message_id) continue;
    // PRINTER_PROPS_CALLBACK_RSP / DOC_PROPS_CALLBACK_RSP: Reserved.
    (void)in.le32();
    if (!in.ok()) [[unlikely]] return drop(channels, channel);
    const bool cancel = ui.cancel_pending;
    const uint32_t cancel_message = ui.cancel_message;
    const uint32_t callback = ui.callback;
    ui = Ui();
    if (cancel) {
      ByteBuffer reply(allocator_);
      if (!header(&reply, 0, cancel_message) || !reply.put32(hr::kOk)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
      if (!send(channels, channel, reply.view())) [[unlikely]] return false;
    }
    return release_callback(channels, channel, callback);
  }
  // Otherwise a request of the server on its own interface: only the common functions can be.
  const uint32_t function = in.le32();
  if (!in.ok()) [[unlikely]] return drop(channels, channel);
  if (function == exps::kRelease) {
    for (uint32_t& c : channel.callbacks)
      if (c == interface_id) c = 0;
    // A dialog that would have called back on it is closed: nothing can carry its answer.
    for (Ui& ui : channel.ui) {
      if (!ui.used || ui.callback != interface_id) continue;
      if (ui.prompt && prompts_) prompts_->withdraw(ui.prompt);
      const bool cancel = ui.cancel_pending;
      const uint32_t cancel_message = ui.cancel_message;
      ui = Ui();
      if (cancel) {
        ByteBuffer reply(allocator_);
        if (!header(&reply, 0, cancel_message) || !reply.put32(hr::kOk)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
        if (!send(channels, channel, reply.view())) [[unlikely]] return false;
      }
    }
    return true;
  }
  if (function == exps::kQueryInterface) {
    (void)in.take(16);
    if (!in.ok()) [[unlikely]] return drop(channels, channel);
  }
  ByteBuffer reply(allocator_);
  if (!header(&reply, interface_id, message_id)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send(channels, channel, reply.view());
}

// --- timers -----------------------------------------------------------------------------------------------------------------------------

bool XpsPrinting::poll(DynamicChannels& channels, uint64_t now_ms) {
  for (UniquePointer<Channel>& c : channels_) {
    if (!c) continue;
    Channel& channel = *c;
    bool timed_out = false;
    for (Ui& ui : channel.ui) {
      if (!ui.used) continue;
      if (ui.callback_sent) {
        // 3.1.2: unanswered after 60 seconds, the request fails (STATUS_TRANSACTION_TIMED_OUT) and the channel is disconnected.
        timed_out |= now_ms - ui.sent_ms >= kRequestTimeoutMs;
        continue;
      }
      bool accepted = false;
      DriverSettings settings;
      if (ui.prompt && prompts_ && prompts_->take_answer(ui.prompt, &accepted, &settings)) {
        if (!finish_ui(channels, channel, ui, accepted, settings)) [[unlikely]] return false;
      }
    }
    if (timed_out && !drop(channels, channel)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::remote::rdp
