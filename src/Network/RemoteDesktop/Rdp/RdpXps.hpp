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

// Easy Print (MS-RDPEXPS): the XPS Print Virtual Channel Extension, the client's end. A Windows server prints to a printer announced with
// RDPDR_PRINTER_ANNOUNCE_FLAG_XPSFORMAT (Rdp/RdpDevices.hpp) through its own XPS driver, which asks the client's printer driver
// (IEasyPrintDriver, EasyPrint.hpp) everything a driver is asked, over two dynamic channels, one of each for every printer:
//
//   * "TSVCTKT", the Printer Ticket Interface (2.2.3): the versions (1), binding the channel to a printer (ClientPrinterId: the rdpdr
//     DeviceId), the driver's private namespace, PrintTicket <-> DEVMODE, PrintCapabilities (with or without a ticket), validating a ticket;
//   * "XPSRD", the Printer Driver Interface (2.2.4): opening the printer, every DeviceCapabilities index at once and one at a time,
//     DrvConvertDevMode, DocumentProperties, the MXDC PDEV adjustment, and the user interface: a printer's properties and a document's
//     settings shown on this computer (PrintPrompts, EasyPrint.hpp), answered later through the callback interface the server gave, and
//     withdrawn and moved by the server.
//
// Every message starts with SHARED_MSG_HEADER (2.2.1): InterfaceId, MessageId, and FunctionId in requests. The rules of 3.1.5.1: a request on
// an interface that is not valid (not 0, nor a callback the server gave and has not released) or a reply to no request of this end closes the
// channel; a FunctionId this end does not know is answered with the header alone; a payload that does not parse closes the channel; a Query
// Interface is answered with the failure QI_RSP (no NewInterfaceId); an Interface Release is never answered. A request of this end (a callback)
// not answered within kRequestTimeoutMs fails and closes the channel (3.1.2). On the driver channel nothing but INIT_PRINTER_REQ is accepted
// first: anything else is ignored and the channel closed (3.2.5.3.1).
#pragma once
#include "Network/RemoteDesktop/EasyPrint.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware {
class IPrinter;
}

namespace network::remote::rdp {

// The printers rdpdr announced in XPS mode (RdpDevices): the printer with the DeviceId `client_printer_id`, or null.
class IXpsPrinters {
 public:
  virtual hardware::IPrinter* xps_printer(uint32_t client_printer_id) = 0;

 protected:
  ~IXpsPrinters() = default;
};

namespace exps {
constexpr uint32_t kRelease = 0x00000001, kQueryInterface = 0x00000002;
// Printer Ticket Interface.
constexpr uint32_t kGetSupportedVersions = 0x100, kBindPrinter = 0x101, kQueryDeviceNamespace = 0x102, kTicketToDevmode = 0x103, kDevmodeToTicket = 0x104,
                   kPrintCaps = 0x105, kPrintCapsFromTicket = 0x106, kValidateTicket = 0x107;
// Printer Driver Interface.
constexpr uint32_t kInitPrinter = 0x100, kGetAllDevCaps = 0x101, kConvertDevmode = 0x102, kGetDeviceCap = 0x104, kDocProperties = 0x105,
                   kAsyncDocProperties = 0x106, kAsyncPrinterProperties = 0x107, kCancelAsyncDocProperties = 0x109, kCancelAsyncPrinterProperties = 0x10A,
                   kMoveDocProperties = 0x10B, kGetPdevAdjustment = 0x10C;
// The callback interfaces' one function (PRINTER_PROPS_CALLBACK_REQ, DOC_PROPS_CALLBACK_REQ).
constexpr uint32_t kCallback = 0x100;
constexpr uint32_t kTicketVersion = 1;
constexpr uint32_t kBindNoSnapshot = 1;   // OEMPT_NOSNAPSHOT: every DEVMODE setting is in the ticket, none needs a snapshot
constexpr uint32_t kPrinterPropertiesNoPermission = 1;
// TSPRINTER_PROPERTY types (2.2.7).
constexpr uint32_t kPropertyInt32 = 2, kPropertyInt64 = 3, kPropertyByte = 4, kPropertyBuffer = 0xA;
}  // namespace exps

class XpsPrinting final : public IDynamicChannelListener {
 public:
  static constexpr const char* kTicketName = "TSVCTKT";
  static constexpr const char* kDriverName = "XPSRD";
  static constexpr uint32_t kMaxChannels = 40;          // (a ticket and a driver channel for each of rdpdr's 16 printers, and spares)
  static constexpr uint32_t kMaxUi = 4;                 // user interface requests open on one channel
  static constexpr uint32_t kMaxCallbacks = 8;          // callback interfaces held on one channel
  static constexpr uint64_t kRequestTimeoutMs = 60000;  // 3.1.2
  static constexpr uint32_t kMaxDevmode = 1u << 20;     // the largest DEVMODE taken in

  // `prompts` (may be null: no user interface, so the requests that need one fail) is where questions for the user go.
  XpsPrinting(allocators::IAllocator& allocator, IChannelHost& host, IXpsPrinters& printers, IEasyPrintDriver& driver, PrintPrompts* prompts);
  ~XpsPrinting();
  XpsPrinting(const XpsPrinting&) = delete;
  XpsPrinting& operator=(const XpsPrinting&) = delete;

  // The user's answers, and the timeouts of this end's requests. False ends the session.
  bool poll(DynamicChannels& channels, uint64_t now_ms);
  // A request of this end waits for the server, or a question for the user: poll() soon.
  bool busy() const;
  // (for the tests) channels open, and user interface requests open on them.
  uint32_t channel_count() const;
  uint32_t ui_count() const;

  // IDynamicChannelListener
  bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) override;
  bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) override;
  void dvc_closed(DynamicChannels& channels, uint32_t channel_id) override;

 private:
  enum class UiKind : uint8_t { PrinterProperties, AsyncDocument, SyncDocument };
  struct Ui {
    bool used = false;
    UiKind kind = UiKind::AsyncDocument;
    uint32_t prompt = 0;              // PrintPrompts id (0: not asked yet)
    uint32_t callback = 0;            // the server's callback interface (async kinds)
    uint32_t request_message = 0;     // (SyncDocument) the DOC_PROPERTIES_REQ's MessageId, answered when the user is done
    uint32_t mode = 0;                // the request's fMode
    uint32_t out_size = 0;            // the most DEVMODE bytes the server takes back
    DriverSettings settings;
    bool callback_sent = false;       // the callback request is out, as MessageId callback_message
    uint32_t callback_message = 0;
    uint64_t sent_ms = 0;
    bool cancel_pending = false;      // a cancel request waits for the callback's reply: its MessageId
    uint32_t cancel_message = 0;
  };
  struct Channel {
    uint32_t id = 0;
    bool driver = false;              // XPSRD (else TSVCTKT)
    bool bound = false;               // a printer is bound (BIND_PRINTER_REQ) or opened (INIT_PRINTER_REQ)
    bool main_released = false;       // the server released InterfaceId 0
    uint32_t printer_id = 0;
    uint32_t callbacks[kMaxCallbacks] = {};   // callback interfaces given by the server and not released (0: free)
    Ui ui[kMaxUi];
    uint32_t next_message = 0;        // MessageIds of this end's requests
  };

  Channel* find(uint32_t channel_id);
  hardware::IPrinter* printer_of(const Channel& channel);
  bool send(DynamicChannels& channels, Channel& channel, ConstByteView message);
  // Closes a channel whose peer broke the rules (the session goes on).
  bool drop(DynamicChannels& channels, Channel& channel);
  bool ticket_request(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, uint32_t function, ByteReader& in);
  bool driver_request(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, uint32_t function, ByteReader& in);
  bool callback_message(DynamicChannels& channels, Channel& channel, uint32_t interface_id, uint32_t message_id, ByteReader& in);
  bool start_ui(DynamicChannels& channels, Channel& channel, uint32_t message_id, UiKind kind, uint32_t mode, uint64_t window, ConstByteView devmode,
                uint32_t out_size, uint32_t callback, bool read_only);
  bool finish_ui(DynamicChannels& channels, Channel& channel, Ui& ui, bool accepted, const DriverSettings& settings);
  bool cancel_ui(DynamicChannels& channels, Channel& channel, uint32_t message_id, UiKind kind);
  bool release_callback(DynamicChannels& channels, Channel& channel, uint32_t callback);
  bool callback_valid(const Channel& channel, uint32_t interface_id) const;
  // DocumentProperties of `settings` with `mode`, as a DOC_PROPERTIES_RSP's or a DOC_PROPS_CALLBACK_REQ's ReturnValue, ErrorCode and DEVMODE.
  bool document_properties(Channel& channel, uint32_t mode, uint32_t out_size, const DriverSettings& settings, bool cancelled, int32_t* value,
                           uint32_t* error, ByteBuffer* devmode);

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  IXpsPrinters& printers_;
  IEasyPrintDriver& driver_;
  PrintPrompts* prompts_;
  UniquePointer<Channel> channels_[kMaxChannels];
};

}  // namespace network::remote::rdp
