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

// Printing an XPS document: its print ticket (the job's, merged with the first document's and the first page's) chooses the paper,
// orientation, copies, duplex, colour, resolution, tray and draft mode where the printer can do them; each page is drawn at the printer's
// resolution in bands and sent in the printer's language (PCL raster, 1-bit halftoned or PCL 5c RGB; PostScript images, grey or RGB) as
// one job of hardware::PrintJob.
//
// A page is printed at its real size from the top left of the sheet (positions on the page are positions on the paper, less the margin
// the engine cannot mark); a page larger than the sheet is shrunk to fit and centred, and a page whose orientation is not the sheet's
// is turned a quarter. The Reverse orientations of a ticket turn the page half round.
#pragma once
#include "Document/Xps/XpsRenderer.hpp"
#include "Hardware/Printer/Halftone.hpp"
#include "Hardware/Printer/PrinterTypes.hpp"

namespace document::xps {

struct XpsPrintRequest {
  const char* job_name = "XPS document";
  uint32_t first_page = 1, last_page = 0;   // counted from 1 across all the documents; 0 for the last means to the end
  hardware::Halftone halftone = hardware::Halftone::ErrorDiffusion;   // mono PCL pages
  // What the user chose over the ticket (0 or false: the ticket decides, else the printer's default).
  uint16_t dpi = 0, copies = 0;
  bool toner_save = false;
  bool force_paper = false, force_orientation = false, force_mono = false;
  hardware::PaperSize paper = hardware::PaperSize::A4;
  bool landscape = false;
};

// The settings of the job on `printer`; Unprintable if the printer has neither PCL nor PostScript or none of its papers fits.
[[nodiscard]] Status xps_job_settings(XpsDocument& document, const hardware::PrinterInfo& printer, const XpsPrintRequest& request, hardware::JobSettings* out,
                                      bool* reverse = nullptr);

// Draws the pages and writes the whole job (PJL and PCL or PostScript) into `job`; `pages` gets the number printed.
[[nodiscard]] Status build_xps_job(allocators::IAllocator& allocator, const hardware::PrinterInfo& printer, ConstByteView xps, const XpsPrintRequest& request,
                                   ByteBuffer* job, uint32_t* pages = nullptr);

// Where page `width` x `height` (1/96 inch) goes on the printable area of a sheet `sheet_w` x `sheet_h` dots at `dpi` with `margin`
// dots that the engine cannot mark (as above: real size, or shrunk and centred, turned to the sheet's orientation, `reverse` half round).
Matrix page_to_printable(double width, double height, uint32_t dpi, uint32_t sheet_w, uint32_t sheet_h, uint32_t margin, bool reverse);

}  // namespace document::xps
