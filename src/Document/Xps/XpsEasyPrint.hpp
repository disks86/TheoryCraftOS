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

// Remote Desktop Easy Print's client printer driver (Network/RemoteDesktop/EasyPrint.hpp) made of this system's printer driver
// (XpsPrintDriver.hpp) and XPS renderer (XpsPrint.hpp): what a redirected printer can do is what build_xps_job makes it do, and an XPS job
// from the server is rendered to the printer's PCL or PostScript with the settings its print tickets give.
#pragma once
#include "Network/RemoteDesktop/EasyPrint.hpp"

namespace document::xps {

class EasyPrintDriver final : public network::remote::IEasyPrintDriver {
 public:
  explicit EasyPrintDriver(allocators::IAllocator& allocator) : allocator_(allocator) {}

  DriverSettings defaults(const hardware::PrinterInfo& printer) override;
  bool read_devmode(const hardware::PrinterInfo& printer, ConstByteView devmode, DriverSettings* settings) override;
  bool write_devmode(const hardware::PrinterInfo& printer, StringView name, const DriverSettings& settings, ByteBuffer* out) override;
  bool constrain(const hardware::PrinterInfo& printer, DriverSettings* settings) override;
  bool convert_devmode(const hardware::PrinterInfo& printer, StringView name, uint32_t mode, ConstByteView in, ConstByteView out_format, ByteBuffer* out,
                       uint32_t* error) override;
  int32_t device_capability(const hardware::PrinterInfo& printer, uint16_t index, const DriverSettings& settings, ByteBuffer* out) override;
  uint32_t devmode_to_ticket(const hardware::PrinterInfo& printer, ConstByteView devmode, ConstByteView ticket_in, ByteBuffer* ticket_out) override;
  uint32_t ticket_to_devmode(const hardware::PrinterInfo& printer, StringView name, ConstByteView ticket, ConstByteView devmode_in,
                             ByteBuffer* devmode_out) override;
  uint32_t print_capabilities(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) override;
  uint32_t validate_ticket(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) override;
  network::remote::EasyPrintResult print_xps(hardware::IPrinter& printer, ConstByteView xps, StringView job_name, uint32_t* pages) override;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace document::xps
