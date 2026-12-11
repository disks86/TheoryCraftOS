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

#include "Document/Xps/XpsEasyPrint.hpp"
#include "Document/Xps/XpsPrint.hpp"
#include "Hardware/Printer/IPrinter.hpp"

namespace document::xps {

using network::remote::EasyPrintResult;

DriverSettings EasyPrintDriver::defaults(const hardware::PrinterInfo& printer) { return PrintDriver(allocator_, printer, "").defaults(); }

bool EasyPrintDriver::read_devmode(const hardware::PrinterInfo& printer, ConstByteView devmode, DriverSettings* settings) {
  return PrintDriver(allocator_, printer, "").read_devmode(devmode, settings);
}

bool EasyPrintDriver::write_devmode(const hardware::PrinterInfo& printer, StringView name, const DriverSettings& settings, ByteBuffer* out) {
  return PrintDriver(allocator_, printer, name).write_devmode(settings, out);
}

bool EasyPrintDriver::constrain(const hardware::PrinterInfo& printer, DriverSettings* settings) {
  return PrintDriver(allocator_, printer, "").constrain(settings);
}

bool EasyPrintDriver::convert_devmode(const hardware::PrinterInfo& printer, StringView name, uint32_t mode, ConstByteView in, ConstByteView out_format,
                                      ByteBuffer* out, uint32_t* error) {
  return PrintDriver(allocator_, printer, name).convert_devmode(mode, in, out_format, out, error);
}

int32_t EasyPrintDriver::device_capability(const hardware::PrinterInfo& printer, uint16_t index, const DriverSettings& settings, ByteBuffer* out) {
  return PrintDriver(allocator_, printer, "").device_capability(index, settings, out);
}

uint32_t EasyPrintDriver::devmode_to_ticket(const hardware::PrinterInfo& printer, ConstByteView devmode, ConstByteView ticket_in, ByteBuffer* ticket_out) {
  PrintDriver driver(allocator_, printer, "");
  DriverSettings s = driver.defaults();
  bool conflict = false;
  if (!ticket_in.empty()) {
    const uint32_t r = driver.read_print_ticket(ticket_in, &s, &conflict);
    if (r != hresult::kOk) [[unlikely]] return r;
  }
  if (!devmode.empty() && !driver.read_devmode(devmode, &s)) [[unlikely]] return hresult::kInvalidArg;
  return driver.write_print_ticket(s, ticket_out) ? hresult::kOk : hresult::kOutOfMemory;
}

uint32_t EasyPrintDriver::ticket_to_devmode(const hardware::PrinterInfo& printer, StringView name, ConstByteView ticket, ConstByteView devmode_in,
                                            ByteBuffer* devmode_out) {
  PrintDriver driver(allocator_, printer, name);
  DriverSettings s = driver.defaults();
  if (!devmode_in.empty() && !driver.read_devmode(devmode_in, &s)) [[unlikely]] return hresult::kInvalidArg;
  bool conflict = false;
  const uint32_t r = driver.read_print_ticket(ticket, &s, &conflict);
  if (r != hresult::kOk) [[unlikely]] return r;
  return driver.write_devmode(s, devmode_out) ? hresult::kOk : hresult::kOutOfMemory;
}

uint32_t EasyPrintDriver::print_capabilities(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) {
  PrintDriver driver(allocator_, printer, "");
  DriverSettings s = driver.defaults();
  bool conflict = false;
  if (!ticket.empty()) {
    const uint32_t r = driver.read_print_ticket(ticket, &s, &conflict);
    if (r != hresult::kOk) [[unlikely]] return r;
  }
  return driver.write_print_capabilities(s, out) ? hresult::kOk : hresult::kOutOfMemory;
}

uint32_t EasyPrintDriver::validate_ticket(const hardware::PrinterInfo& printer, ConstByteView ticket, ByteBuffer* out) {
  PrintDriver driver(allocator_, printer, "");
  DriverSettings s = driver.defaults();
  bool conflict = false;
  const uint32_t r = driver.read_print_ticket(ticket, &s, &conflict);
  if (r != hresult::kOk) [[unlikely]] return r;
  if (!driver.write_print_ticket(s, out)) [[unlikely]] return hresult::kOutOfMemory;
  return conflict ? hresult::kPtConflictResolved : hresult::kPtNoConflict;
}

EasyPrintResult EasyPrintDriver::print_xps(hardware::IPrinter& printer, ConstByteView xps, StringView job_name, uint32_t* pages) {
  *pages = 0;
  char name[64] = {};
  const uint64_t length = job_name.size() < sizeof name - 1 ? job_name.size() : sizeof name - 1;
  for (uint64_t i = 0; i < length; ++i) name[i] = job_name[i];
  XpsPrintRequest request;
  request.job_name = name;
  ByteBuffer job(allocator_);
  const Status s = build_xps_job(allocator_, printer.info(), xps, request, &job, pages);
  switch (s) {
    case Status::Ok: break;
    case Status::BadArgument: return EasyPrintResult::Empty;   // (no pages: build_xps_job's only BadArgument for the whole range)
    case Status::NotXps: return EasyPrintResult::NotXps;
    case Status::Damaged: return EasyPrintResult::Damaged;
    case Status::OutOfMemory: return EasyPrintResult::OutOfMemory;
    case Status::TooLarge: return EasyPrintResult::TooLarge;
    case Status::UnsupportedImage:
    case Status::UnsupportedFont:
    case Status::Unprintable: return EasyPrintResult::Unsupported;
  }
  if (!printer.submit(job.view(), name)) [[unlikely]] return EasyPrintResult::QueueFull;
  return EasyPrintResult::Printed;
}

}  // namespace document::xps
