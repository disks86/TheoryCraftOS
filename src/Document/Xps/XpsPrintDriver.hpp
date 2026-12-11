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

// This system's printer driver as Windows sees one: what a Windows printer driver answers about a printer, worked out from what the
// printer is (hardware::PrinterInfo) and what build_xps_job (XpsPrint.hpp) can make it do. Remote Desktop's Easy Print (MS-RDPEXPS,
// Network/RemoteDesktop/Rdp/RdpXps.hpp) asks these questions of the client's driver for every redirected printer:
//
//   * the DEVMODEW (wingdi.h): the public part (dmSpecVersion 0x0401, 220 bytes) with dmFields saying which members the driver uses, and
//     an 8-byte private part (dmDriverExtra) with what the public part has no member for (the reverse orientations, draft, black and
//     white as against grey). Read back with every member checked; DrvConvertDevMode's three modes; DocumentPropertiesW's modes;
//   * DeviceCapabilitiesW for every DC_ index (1 to 35), in the layouts wingdi.h gives (WORD, POINT and LONG arrays, fixed-size WCHAR
//     names); the Windows 95 indices answer -1 as Windows NT does;
//   * Print Schema documents (the Print Schema Specification 1.0): PrintCapabilities (paper sizes with their dimensions, the imageable
//     area of the selected paper, orientation, two-sided printing, colour, resolutions, paper sources, quality, copies as a parameter),
//     PrintTickets written from a DEVMODE, and tickets read (in UTF-8 or UTF-16), checked against the printer and turned into a DEVMODE,
//     with whether anything had to be changed (S_PT_CONFLICT_RESOLVED).
//
// What the driver can do is exactly what build_xps_job does: the printer's papers, portrait and landscape (and turned half round), 1 to 999
// copies (not collated: PCL's and PostScript's copy counts repeat each page), two-sided on a printer with a duplexer, colour on a colour
// printer, 300/600/1200 dpi up to the printer's maximum, automatic/manual/tray 1/tray 2, draft (toner saving). Nothing is offered that the
// job would not honour.
#pragma once
#include "Document/Xps/XpsPrintTicket.hpp"
#include "Hardware/Printer/PrinterTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace document::xps {

// What a document is to be printed with: the driver's settings (its DEVMODE and its tickets say this).
struct DriverSettings {
  hardware::PaperSize paper = hardware::PaperSize::A4;
  bool landscape = false;
  bool reverse = false;                    // the orientation turned half round (ReversePortrait, ReverseLandscape)
  uint16_t copies = 1;
  hardware::Duplex duplex = hardware::Duplex::OneSided;
  bool color = false;
  bool monochrome = false;                 // without colour: black and white rather than grey (the ticket's Monochrome)
  uint16_t dpi = 600;
  hardware::PaperSource source = hardware::PaperSource::Auto;
  bool draft = false;                      // toner saving
  bool operator==(const DriverSettings& o) const {
    return paper == o.paper && landscape == o.landscape && reverse == o.reverse && copies == o.copies && duplex == o.duplex && color == o.color &&
           monochrome == o.monochrome && dpi == o.dpi && source == o.source && draft == o.draft;
  }
};

// wingdi.h values the driver reads and writes.
namespace devmode {
constexpr uint16_t kSpecVersion = 0x0401, kSpecVersion400 = 0x0400, kSpecVersion351 = 0x0320;
constexpr uint16_t kDriverVersion = 0x0100;        // this driver's (DC_DRIVER, dmDriverVersion)
constexpr uint32_t kPublicSize = 220, kPublicSize400 = 212, kPublicSize351 = 188;   // sizeof(DEVMODEW) for each dmSpecVersion
constexpr uint32_t kMinimumSize = 76;              // through dmFields: less is not a DEVMODEW
constexpr uint32_t kPrivateSize = 8;               // dmDriverExtra: signature, version, flags
constexpr uint32_t kSize = kPublicSize + kPrivateSize;
constexpr uint32_t kPrivateSignature = 0x50584354; // "TCXP"
constexpr uint16_t kPrivateReverse = 1, kPrivateDraft = 2, kPrivateMonochrome = 4;
// dmFields
constexpr uint32_t kOrientation = 0x1, kPaperSize = 0x2, kPaperLength = 0x4, kPaperWidth = 0x8, kScale = 0x10, kCopies = 0x100, kDefaultSource = 0x200,
                   kPrintQuality = 0x400, kColor = 0x800, kDuplex = 0x1000, kYResolution = 0x2000, kTTOption = 0x4000, kCollate = 0x8000,
                   kFormName = 0x10000, kMediaType = 0x2000000;
constexpr int16_t kOrientPortrait = 1, kOrientLandscape = 2;
constexpr int16_t kPaperLetter = 1, kPaperLegal = 5, kPaperExecutive = 7, kPaperA4 = 9, kPaperA5 = 11, kPaperB5 = 13, kPaperMonarch = 37, kPaperA6 = 70;
constexpr int16_t kBinUpper = 1, kBinLower = 2, kBinManual = 4, kBinAuto = 7;
constexpr int16_t kResDraft = -1, kResLow = -2, kResMedium = -3, kResHigh = -4;
constexpr int16_t kColorMonochrome = 1, kColorColor = 2;
constexpr int16_t kDuplexSimplex = 1, kDuplexVertical = 2, kDuplexHorizontal = 3;
constexpr int16_t kTTBitmap = 1;
constexpr int16_t kCollateFalse = 0;
// DrvConvertDevMode's modes.
constexpr uint32_t kConvert = 1, kConvert351 = 2, kDriverDefault = 4;
// DocumentPropertiesW's modes (DM_OUT_DEFAULT is not supported on Windows NT: drivers pass it over).
constexpr uint32_t kOutDefault = 1, kOutBuffer = 2, kInPrompt = 4, kInBuffer = 8;
constexpr int32_t kIdOk = 1, kIdCancel = 2;
}  // namespace devmode

// DeviceCapabilitiesW's indices (wingdi.h).
namespace devcap {
enum : uint16_t {
  kFields = 1, kPapers = 2, kPaperSize = 3, kMinExtent = 4, kMaxExtent = 5, kBins = 6, kDuplex = 7, kSize = 8, kExtra = 9, kVersion = 10, kDriver = 11,
  kBinNames = 12, kEnumResolutions = 13, kFileDependencies = 14, kTrueType = 15, kPaperNames = 16, kOrientation = 17, kCopies = 18, kBinAdjust = 19,
  kEmfCompliant = 20, kDatatypeProduced = 21, kCollate = 22, kManufacturer = 23, kModel = 24, kPersonality = 25, kPrintRate = 26, kPrintRateUnit = 27,
  kPrinterMem = 28, kMediaReady = 29, kStaple = 30, kPrintRatePpm = 31, kColorDevice = 32, kNup = 33, kMediaTypeNames = 34, kMediaTypes = 35,
};
constexpr uint16_t kLast = kMediaTypes;
}  // namespace devcap

// The Print Schema results of a ticket operation (prntvpt.h) and the other HRESULTs the driver gives.
namespace hresult {
constexpr uint32_t kOk = 0, kPtNoConflict = 0x00040001, kPtConflictResolved = 0x00040002, kPrintTicketFormat = 0x80040003,
                   kPrintCapabilitiesFormat = 0x80040004, kVersionNotSupported = 0x80040001, kOutOfMemory = 0x8007000E, kInvalidArg = 0x80070057,
                   kUnexpected = 0x8000FFFF;
constexpr uint32_t from_win32(uint32_t error) { return error == 0 ? 0 : (error & 0xFFFF) | 0x80070000u; }
}  // namespace hresult

namespace win32 {
constexpr uint32_t kSuccess = 0, kNotSupported = 50, kInvalidParameter = 87, kInsufficientBuffer = 122, kCancelled = 1223, kInvalidWindowHandle = 1400,
                   kInvalidPrinterName = 1801;
}  // namespace win32

class PrintDriver {
 public:
  static constexpr uint16_t kMaxCopies = 999;

  // `printer_name` (copied, up to 31 characters in the DEVMODE's dmDeviceName) is the queue's name.
  PrintDriver(allocators::IAllocator& allocator, const hardware::PrinterInfo& printer, StringView printer_name);

  const hardware::PrinterInfo& printer() const { return printer_; }
  // The settings a new document gets: the first of A4, Letter, ... the printer has (Letter first for a printer whose papers are
  // North American only), portrait, one copy, one-sided, colour on a colour printer, the printer's native resolution, automatic tray.
  DriverSettings defaults() const;
  // Brings `settings` within what the printer can do; true if something had to change.
  bool constrain(DriverSettings* settings) const;
  // The resolutions offered (300, 600, 1200 up to the printer's maximum), lowest first; returns how many.
  uint32_t resolutions(uint16_t out[3]) const;
  // The papers offered, in PaperSize order.
  uint32_t papers(hardware::PaperSize out[static_cast<uint8_t>(hardware::PaperSize::Count)]) const;

  // --- DEVMODEW
  // dmFields of this driver's DEVMODE (DC_FIELDS).
  uint32_t devmode_fields() const;
  // The whole DEVMODEW of `settings` (kSize bytes), appended to `out`.
  [[nodiscard]] bool write_devmode(const DriverSettings& settings, ByteBuffer* out) const;
  // Reads a DEVMODEW over `settings`: each member dmFields names, within dmSize, that is valid and that the printer can do replaces the
  // setting (others are passed over, as a driver validating a DEVMODE does); the private part only when it is this driver's. False (and
  // `settings` unchanged) if it is not a DEVMODEW: shorter than kMinimumSize, or dmSize + dmDriverExtra past its end.
  [[nodiscard]] bool read_devmode(ConstByteView devmode, DriverSettings* settings) const;
  // DrvConvertDevMode: kDriverDefault (the defaults), kConvert (`in` in the format of `out_format`, a DEVMODE whose dmSize and
  // dmSpecVersion are those wanted, or this driver's when it gives none), kConvert351 (`in` as a 3.51 DEVMODE). False with the Win32
  // error in `*error` (ERROR_INVALID_PARAMETER for a mode or an `in` that is not valid).
  [[nodiscard]] bool convert_devmode(uint32_t mode, ConstByteView in, ConstByteView out_format, ByteBuffer* out, uint32_t* error) const;

  // --- DeviceCapabilitiesW
  // The return value of DeviceCapabilitiesW(index) for a document with `settings`, and (when `out` is not null) what it writes to
  // pOutput, appended to `out`.
  int32_t device_capability(uint16_t index, const DriverSettings& settings, ByteBuffer* out) const;

  // --- Print Schema
  // The PrintTicket of `settings` (UTF-8), appended to `out`.
  [[nodiscard]] bool write_print_ticket(const DriverSettings& settings, ByteBuffer* out) const;
  // Reads a PrintTicket (UTF-8, or UTF-16 with its byte order mark) over `settings`, constrained to the printer. `*conflict` is true if
  // the ticket asked for something the printer cannot do (it was replaced). PrintTicketFormat if it is not a PrintTicket, OutOfMemory.
  [[nodiscard]] uint32_t read_print_ticket(ConstByteView xml, DriverSettings* settings, bool* conflict) const;
  // The PrintCapabilities document for a job with `settings` (the imageable area is the selected paper's), appended to `out`.
  [[nodiscard]] bool write_print_capabilities(const DriverSettings& settings, ByteBuffer* out) const;
  // The default namespace of the driver's private features (QueryDeviceNamespace): kNsDriverKeywords.
  static StringView device_namespace() { return kNsDriverKeywords; }

 private:
  allocators::IAllocator& allocator_;
  hardware::PrinterInfo printer_;
  char name_[32] = {};
};

// A printer's paper in Windows' terms (DMPAPER_ code, form name) and the Print Schema's (keyword).
int16_t dmpaper_of(hardware::PaperSize paper);
const char* form_name_of(hardware::PaperSize paper);
const char* psk_paper_of(hardware::PaperSize paper);
// The XML of a Print Schema document in UTF-8: `bytes` as they are, without a UTF-8 byte order mark, or converted from UTF-16 (little or
// big endian, with its mark, or without one when it starts with '<'). False if memory ran out.
[[nodiscard]] bool xml_as_utf8(ConstByteView bytes, String* out);

}  // namespace document::xps
