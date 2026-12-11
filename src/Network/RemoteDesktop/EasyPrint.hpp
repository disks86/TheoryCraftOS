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

// Remote Desktop Easy Print: what the RDP client asks of this computer to let a Windows server print to its printers in XPS.
//
//   * IEasyPrintDriver: the client printer driver (MS-RDPEXPS calls it so): the answers about a printer that the server's Easy Print driver
//     asks over the channels "TSVCTKT" and "XPSRD" (Rdp/RdpXps.hpp), and the printing of an XPS job that arrives on rdpdr. Implemented by
//     document::xps::EasyPrintDriver (Document/Xps/XpsEasyPrint.hpp) over the system's XPS renderer; kept behind this interface so the
//     session does not link the renderer where it is not wanted (a session without one offers its printers for PostScript and PCL only).
//   * PrintPrompts: the questions the server asks the user through the driver (a document's printing settings, a printer's properties),
//     shared between the session's thread, which asks, moves and withdraws them and takes the answers, and the interface's thread, which
//     shows them (Desktop/RemoteDesktop.cpp) and answers.
#pragma once
#include <stdint.h>
#include "Document/Xps/XpsPrintDriver.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware {
class IPrinter;
}

namespace network::remote {

using document::xps::DriverSettings;

// How a printed XPS job went.
enum class EasyPrintResult : uint8_t {
  Printed,
  Empty,          // the document has no pages: nothing was printed
  NotXps,         // not an XPS document
  Damaged,        // an XPS document that cannot be read
  TooLarge,       // a part or a page past the renderer's limits
  Unsupported,    // an image or font the renderer does not read, or a page the printer cannot print
  OutOfMemory,
  QueueFull,      // the printer took no job
};

class IEasyPrintDriver {
 public:
  // --- the settings of a document (a DEVMODE in, a DEVMODE out)
  virtual DriverSettings defaults(const hardware::PrinterInfo& printer) = 0;
  // A DEVMODE over `settings`; false if it is not one (settings unchanged).
  virtual bool read_devmode(const hardware::PrinterInfo& printer, ConstByteView devmode, DriverSettings* settings) = 0;
  virtual bool write_devmode(const hardware::PrinterInfo& printer, StringView name, const DriverSettings& settings, ByteBuffer* out) = 0;
  // `settings` within what the printer can do; true if something changed.
  virtual bool constrain(const hardware::PrinterInfo& printer, DriverSettings* settings) = 0;
  // DrvConvertDevMode (document::xps::PrintDriver::convert_devmode).
  virtual bool convert_devmode(const hardware::PrinterInfo& printer, StringView name, uint32_t mode, ConstByteView in, ConstByteView out_format, ByteBuffer* out,
                               uint32_t* error) = 0;
  // DeviceCapabilitiesW: the return value, and what it writes (when `out` is not null).
  virtual int32_t device_capability(const hardware::PrinterInfo& printer, uint16_t index, const DriverSettings& settings, ByteBuffer* out) = 0;

  // --- Print Schema (HRESULTs, document::xps::hresult)
  // IPrintOemPrintTicketProvider::ConvertDevModeToPrintTicket: `ticket_in` (may be empty) updated with what `devmode` (may be empty) says.
  virtual uint32_t devmode_to_ticket(const hardware::PrinterInfo& printer, ConstByteView devmode, ConstByteView ticket_in, ByteBuffer* ticket_out) = 0;
  // ConvertPrintTicketToDevMode: `devmode_in` (may be empty: the defaults) updated with what `ticket` says.
  virtual uint32_t ticket_to_devmode(const hardware::PrinterInfo& printer, StringView name, ConstByteView ticket, ConstByteView devmode_in,
                                     ByteBuffer* devmode_out) = 0;
  // GetPrintCapabilities for the job `ticket` (may be empty: the defaults).
  virtual uint32_t print_capabilities(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) = 0;
  // ValidatePrintTicket: the ticket as the printer will print it; S_PT_NO_CONFLICT or S_PT_CONFLICT_RESOLVED.
  virtual uint32_t validate_ticket(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) = 0;

  // --- printing
  // The XPS document `xps` printed on `printer` as its tickets say (the job's, the document's, each page's). `*pages`: how many went.
  virtual EasyPrintResult print_xps(hardware::IPrinter& printer, ConstByteView xps, StringView job_name, uint32_t* pages) = 0;

 protected:
  ~IEasyPrintDriver() = default;
};

// The questions Easy Print puts to the user (MS-RDPEXPS 3.2.5.3.3): kPrinter, a printer's properties (the server's PrinterProperties: the
// printer's property sheet, shown, then closed); kDocument, a document's printing settings (DocumentProperties with DM_IN_PROMPT: changed,
// then OK or Cancel). Thread-safe: every member takes the lock.
class PrintPrompts {
 public:
  static constexpr uint32_t kMaxPrompts = 8;
  enum class Kind : uint8_t { Printer, Document };
  struct Prompt {
    uint32_t id = 0;               // never 0
    Kind kind = Kind::Document;
    hardware::PrinterInfo printer; // what the dialog offers
    char printer_name[64] = {};
    DriverSettings settings;       // the settings shown (kDocument)
    bool read_only = false;        // (kPrinter) opened without permission to change the printer
    bool has_position = false;     // the server moved it: to (x, y) on this computer's desktop
    int32_t x = 0, y = 0;
    uint32_t window = 0;           // the RemoteApp window it belongs to (MS-RDPERP WindowId; 0: the remote desktop)
  };

  PrintPrompts() = default;
  PrintPrompts(const PrintPrompts&) = delete;
  PrintPrompts& operator=(const PrintPrompts&) = delete;

  // Called (with the lock not held, from the thread that changed something) when there is something for the other side: the interface
  // looks at take_shown() and changes(), the session at take_answer().
  void set_notify(void (*notify)(void* context), void* context);

  // --- the session's side
  // Puts a question; its id, or 0 when kMaxPrompts are open already.
  uint32_t ask(const Prompt& prompt);
  // The question `id` was answered: `*accepted` (OK, as against Cancel or closed), `*settings` as the user left them. False while open.
  bool take_answer(uint32_t id, bool* accepted, DriverSettings* settings);
  // The server withdrew it: the dialog is closed (as cancelled). An answer given meanwhile is kept for take_answer.
  void withdraw(uint32_t id);
  // The server moved it.
  void move(uint32_t id, int32_t x, int32_t y);
  // The session ends: every question is withdrawn and forgotten.
  void clear();

  // --- the interface's side
  // A question not shown yet (marked shown); false if none.
  bool take_shown(Prompt* out);
  // What happened to the question `id` since it was shown: withdrawn (close it), moved (to *x, *y). False if neither.
  bool take_change(uint32_t id, bool* withdrawn, bool* moved, int32_t* x, int32_t* y);
  // The user's answer.
  void answer(uint32_t id, bool accepted, const DriverSettings& settings);

  // (for the tests)
  uint32_t open_count();

 private:
  struct Slot {
    Prompt prompt;
    bool used = false, shown = false, answered = false, accepted = false, withdrawn = false, withdrawal_seen = false, moved = false,
         orphan = false;   // (the session that asked is gone: the answer frees the slot)
  };
  Slot* find(uint32_t id);
  void notify();

  kernel::Mutex mutex_;
  Slot slots_[kMaxPrompts];
  uint32_t next_id_ = 1;
  void (*notify_)(void*) = nullptr;
  void* notify_context_ = nullptr;
};

}  // namespace network::remote
