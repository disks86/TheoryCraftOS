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

// A PrintTicket (the Print Schema, Microsoft's "Print Schema Specification" 1.0 / ECMA-388 annex): the settings a job, a document or a page
// asks for, as the features of the Print Schema Keywords namespace that a printer here can carry out:
//
//   psk:PageMediaSize          the paper (the keyword, or its MediaSizeWidth / MediaSizeHeight in microns when the keyword is not known)
//   psk:PageOrientation        Portrait, Landscape, ReversePortrait, ReverseLandscape
//   psk:JobCopiesAllDocuments, psk:DocumentCopiesAllPages, psk:PageCopies   copies (parameter initializers)
//   psk:JobDuplexAllDocumentsContiguously, psk:DocumentDuplex               OneSided, TwoSidedLongEdge, TwoSidedShortEdge
//   psk:PageOutputColor        Color, Grayscale, Monochrome
//   psk:PageResolution         ResolutionX / ResolutionY (dots per inch)
//   psk:JobInputBin, psk:DocumentInputBin, psk:PageInputBin                 AutoSelect, Manual, Cassette/Upper (tray 1), Lower (tray 2)
//   psk:PageOutputQuality      Draft (toner saving)
//
// Values may be written in place or through psf:ParameterRef to a psf:ParameterInit. Features of other namespaces (a vendor's) are passed
// over: they configure a driver this system does not have. Tickets merge: the page's settings over the document's over the job's.
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"

namespace document::xps {

inline constexpr StringView kNsPrintSchemaKeywords = "http://schemas.microsoft.com/windows/2003/08/printing/printschemakeywords";
inline constexpr StringView kNsPrintSchemaFramework = "http://schemas.microsoft.com/windows/2003/08/printing/printschemaframework";
// The private namespace of this system's printer driver (XpsPrintDriver.hpp): the options the Print Schema Keywords have no name for (the
// second tray, the resolutions). Read here too, so a ticket the driver wrote prints as it says.
inline constexpr StringView kNsDriverKeywords = "http://schemas.theorycraftos.org/printing/2026/driver";

enum class TicketPaper : uint8_t { Unset, A4, Letter, Legal, Executive, A5, B5, A6, Monarch, Other };
enum class TicketOrientation : uint8_t { Unset, Portrait, Landscape, ReversePortrait, ReverseLandscape };
enum class TicketDuplex : uint8_t { Unset, OneSided, LongEdge, ShortEdge };
enum class TicketColor : uint8_t { Unset, Color, Grayscale, Monochrome };
enum class TicketBin : uint8_t { Unset, Auto, Manual, Tray1, Tray2 };

struct PrintTicket {
  TicketPaper paper = TicketPaper::Unset;
  uint32_t media_width_um = 0, media_height_um = 0;   // as the ticket gives them (0: not given)
  TicketOrientation orientation = TicketOrientation::Unset;
  uint32_t copies = 0;                                 // 0: not given
  TicketDuplex duplex = TicketDuplex::Unset;
  TicketColor color = TicketColor::Unset;
  uint32_t dpi_x = 0, dpi_y = 0;
  TicketBin bin = TicketBin::Unset;
  bool draft = false, draft_set = false;
};

// Reads `xml` (a psf:PrintTicket part) and sets in `ticket` what it names, leaving the rest as it was (so a page ticket can be read over a
// job's). Damaged if it is not a PrintTicket.
[[nodiscard]] Status read_print_ticket(allocators::IAllocator& allocator, ConstByteView xml, PrintTicket* ticket);

}  // namespace document::xps
