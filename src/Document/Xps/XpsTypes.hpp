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

// What the XPS reader and renderer (docs/Xps.md) share: the status every step returns, and the namespaces and relationship types of the
// two dialects, Microsoft XPS 1.0 and OpenXPS (ECMA-388), which name the same elements in different namespaces.
#pragma once
#include <stdint.h>
#include "Utility/StringView.hpp"

namespace document::xps {

enum class Status : uint8_t {
  Ok,
  NotXps,             // not a ZIP package, or no FixedDocumentSequence is its start part
  Damaged,            // a part is missing, cut short, or is not the XML or binary it should be
  OutOfMemory,
  TooLarge,           // a part, page or nesting beyond the limits below
  UnsupportedImage,   // an image in a format no decoder here reads (JPEG XR / HD Photo)
  UnsupportedFont,    // a font that is not TrueType (CFF outlines)
  BadArgument,
  Unprintable,        // the printer cannot print the job as asked (no language or paper of it is one the printer has)
};
const char* status_text(Status status);

// Limits on what an untrusted package may make the reader do.
constexpr uint64_t kMaxPartBytes = 256ull << 20;     // one part, after the pieces are joined
constexpr uint32_t kMaxPages = 100000;
constexpr uint32_t kMaxDocuments = 1000;
constexpr uint32_t kMaxXmlNodes = 4u << 20;          // elements in one part

// The two dialects.
inline constexpr StringView kNsXps = "http://schemas.microsoft.com/xps/2005/06";
inline constexpr StringView kNsOxps = "http://schemas.openxps.org/oxps/v1.0";
inline constexpr StringView kNsXpsKey = "http://schemas.microsoft.com/xps/2005/06/resourcedictionary-key";
inline constexpr StringView kNsOxpsKey = "http://schemas.openxps.org/oxps/v1.0/resourcedictionary-key";
inline constexpr StringView kNsMc = "http://schemas.openxmlformats.org/markup-compatibility/2006";
inline constexpr StringView kNsMcOld = "http://schemas.microsoft.com/winfx/2006/markup-compatibility";   // what early producers wrote
inline constexpr StringView kNsXml = "http://www.w3.org/XML/1998/namespace";
inline constexpr StringView kNsOpcRelationships = "http://schemas.openxmlformats.org/package/2006/relationships";
inline constexpr StringView kNsOpcContentTypes = "http://schemas.openxmlformats.org/package/2006/content-types";

// Relationship types (the Microsoft one first).
inline constexpr StringView kRelFixedRepresentation = "http://schemas.microsoft.com/xps/2005/06/fixedrepresentation";
inline constexpr StringView kRelFixedRepresentationOxps = "http://schemas.openxps.org/oxps/v1.0/fixedrepresentation";
inline constexpr StringView kRelPrintTicket = "http://schemas.microsoft.com/xps/2005/06/printticket";
inline constexpr StringView kRelPrintTicketOxps = "http://schemas.openxps.org/oxps/v1.0/printticket";
inline constexpr StringView kRelDiscardControl = "http://schemas.microsoft.com/xps/2005/06/discard-control";
inline constexpr StringView kRelDiscardControlOxps = "http://schemas.openxps.org/oxps/v1.0/discard-control";

}  // namespace document::xps
